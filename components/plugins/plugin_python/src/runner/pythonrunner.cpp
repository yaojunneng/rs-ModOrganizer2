#include "pythonrunner.h"

#pragma warning(disable : 4100)
#pragma warning(disable : 4996)

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include "pybind11_qt/pybind11_qt.h"
#include <pybind11/embed.h>
#include <pybind11/functional.h>
#include <pybind11/stl/filesystem.h>

#include <imoinfo.h>
#include <log.h>
#include <utility.h>

#include "error.h"
#include "pythonutils.h"

using namespace MOBase;
namespace py = pybind11;

namespace mo2::python {

    namespace {

        // Optional early start: the organizer loads runner.dll and calls
        // mo2PythonPreinitStart() right after the splash is shown. A worker thread
        // then only performs the pure CPython interpreter initialization (no
        // Python imports, no Qt) and the Python-level setup (importing mobase,
        // stream/logging configuration), so all of it overlaps plugin loading. The
        // regular PythonRunner::initialize() only joins the thread and checks the
        // result. The worker thread created the interpreter, so it owns CPython's
        // main thread state; later Python calls from the main thread use pybind11's
        // normal gil_scoped_acquire path (which creates a temporary tstate for the
        // calling thread).
        std::thread g_PreinitThread;
        std::atomic<int> g_PreinitState{0};  // 0 none, 1 running, 2 ok, 3 failed
        bool g_PreinitJoined = false;
        bool g_PostInitDone  = false;

        bool postInitImports();

        std::filesystem::path runnerFolder()
        {
            wchar_t path[MAX_PATH];
            HMODULE hm = nullptr;
            if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                         GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                     reinterpret_cast<LPCWSTR>(&runnerFolder), &hm) == 0) {
                return {};
            }
            if (::GetModuleFileNameW(hm, path, MAX_PATH) == 0) {
                return {};
            }
            return std::filesystem::path(path).parent_path();
        }

        std::string utf8OfPath(const std::filesystem::path& p)
        {
            const std::wstring w = p.wstring();
            if (w.empty()) { return {}; }
            const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                                                nullptr, 0, nullptr, nullptr);
            if (n <= 0) { return {}; }
            std::string s(n, '\0');
            ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                                  s.data(), n, nullptr, nullptr);
            return s;
        }

        bool basicGamesBlacklisted(const std::filesystem::path& iniPath)
        {
            // Portable ModOrganizer.ini [pluginBlacklist] section ("N\name=value").
            // Pure Win32 read so no Qt objects are touched on the worker thread.
            std::vector<wchar_t> buf(16384, L'\0');
            const DWORD len = ::GetPrivateProfileSectionW(
                L"pluginBlacklist", buf.data(), static_cast<DWORD>(buf.size()),
                iniPath.wstring().c_str());
            if (len == 0 || len >= buf.size() - 2) { return false; }
            const wchar_t* cur = buf.data();
            while (*cur) {
                std::wstring line(cur);
                cur += line.size() + 1;
                const size_t eq = line.rfind(L'=');
                if (eq == std::wstring::npos) { continue; }
                std::wstring val = line.substr(eq + 1);
                while (!val.empty() && val.front() == L' ') { val.erase(val.begin()); }
                while (!val.empty() && (val.back() == L' ' || val.back() == L'\r')) { val.pop_back(); }
                if (_wcsicmp(val.c_str(), L"basic_games") == 0) {
                    return true;
                }
            }
            return false;
        }

        // Pre-import basic_games (and its games.* submodules) plus cache the
        // BasicGame.setup() store scan results on the preinit worker thread.
        // Plugin QObjects are still instantiated on the main thread by
        // PythonRunner::load(): PythonRunner reloads basic_games, whose __init__
        // then finds a cached setup() and already-cached games.* imports.
        // Disable with MO2_NO_BASICGAMES_PREWARM=1.
        void prewarmBasicGames(const std::filesystem::path& pluginFolder)
        {
            if (std::getenv("MO2_NO_BASICGAMES_PREWARM") != nullptr) { return; }
            try {
                wchar_t exeBuf[MAX_PATH] = {};
                if (::GetModuleFileNameW(nullptr, exeBuf, MAX_PATH) == 0) { return; }
                const auto exeDir = std::filesystem::path(exeBuf).parent_path();
                // only do this for portable instances where ModOrganizer.ini sits next to the exe
                const auto iniPath = exeDir / "ModOrganizer.ini";
                std::error_code ec;
                if (!std::filesystem::exists(iniPath, ec)) { return; }
                if (basicGamesBlacklisted(iniPath)) {
                    MOBase::log::info("python preinit: basic_games prewarm skipped (blacklisted)");
                    return;
                }
                // pluginFolder is <exe>/plugins/plugin_python -> plugins root is its parent
                const auto pluginsRoot = pluginFolder.parent_path();
                if (!std::filesystem::is_directory(pluginsRoot / "basic_games", ec)) { return; }

                const auto t0 = std::chrono::steady_clock::now();
                py::dict scope;
                scope["__builtins__"] = py::module_::import("builtins");
                scope["plugins_dir"] = py::str(utf8OfPath(pluginsRoot).c_str());
                const char* code = R"PY(
import glob, importlib, os, sys
if plugins_dir not in sys.path:
    sys.path.insert(0, plugins_dir)
_bg_dir = os.path.join(plugins_dir, 'basic_games')
_games_dir = os.path.join(_bg_dir, 'games')
if os.path.isdir(_bg_dir) and os.path.isdir(_games_dir):
    import basic_games as _bgpkg
    _BG = _bgpkg.BasicGame
    _snap = (_BG.steam_games, _BG.gog_games, _BG.origin_games, _BG.epic_games, _BG.eadesktop_games)
    def _cached_setup(_snap=_snap, _BG=_BG):
        (_BG.steam_games, _BG.gog_games, _BG.origin_games, _BG.epic_games, _BG.eadesktop_games) = _snap
    _BG.setup = staticmethod(_cached_setup)
    for _f in sorted(glob.glob(os.path.join(_games_dir, '*.py'))):
        _bn = os.path.basename(_f)
        if _bn != '__init__.py' and _bn.endswith('.py'):
            try:
                importlib.import_module('.games.' + _bn[:-3], 'basic_games')
            except Exception:
                pass
)PY";
                py::exec(code, scope);
                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - t0).count();
                MOBase::log::info("python preinit: basic_games prewarmed in {} ms", ms);
            } catch (const py::error_already_set& ex) {
                MOBase::log::warn("python preinit: basic_games prewarm failed (non-fatal): {}", ex.what());
            } catch (const std::exception& ex) {
                MOBase::log::warn("python preinit: basic_games prewarm failed (non-fatal): {}", ex.what());
            }
        }

        void preinitThreadProc()
        {
            try {
                const auto dllDir = runnerFolder();            // .../plugin_python/dlls
                const auto pluginFolder = dllDir.parent_path();  // .../plugin_python
                const auto libpath = pluginFolder / "libs";
                const std::vector<std::filesystem::path> paths{
                    libpath / "pythoncore.zip", libpath,
                    std::filesystem::path{IOrganizer::getPluginDataPath().toStdWString()}};

                static const char* argv0 = "ModOrganizer.exe";
                PyConfig config;
                PyConfig_InitIsolatedConfig(&config);
                config.parse_argv              = 0;
                config.install_signal_handlers = 0;
                config.site_import             = 1;
                config.optimization_level      = 2;
                config.module_search_paths_set = 1;
                for (auto const& path : paths) {
                    PyWideStringList_Append(&config.module_search_paths,
                                            absolute(path).native().c_str());
                }

                py::initialize_interpreter(&config, 1, &argv0, true);
                if (!Py_IsInitialized()) {
                    MOBase::log::error(
                        "failed to init python: failed to initialize interpreter.");
                    g_PreinitState.store(3);
                    return;
                }
                // GIL is held here: run the Python-level setup on this thread
                const bool imported = postInitImports();
                if (imported) {
                    prewarmBasicGames(pluginFolder);
                }
                PyEval_SaveThread();
                MOBase::log::debug("python preinit: interpreter and imports ready (ok={})", imported);
                g_PreinitState.store(imported ? 2 : 3);
            } catch (const py::error_already_set& ex) {
                MOBase::log::error("failed to init python: {}", ex.what());
                g_PreinitState.store(3);
            } catch (const std::exception& ex) {
                MOBase::log::error("failed to init python: {}", ex.what());
                g_PreinitState.store(3);
            }
        }

        void joinPreinit()
        {
            if (!g_PreinitJoined && g_PreinitThread.joinable()) {
                g_PreinitThread.join();
                g_PreinitJoined = true;
            }
        }

        // Must be called with the GIL held.
        bool postInitImports()
        {
            try {
                py::module_ mainModule   = py::module_::import("__main__");
                py::object mainNamespace = mainModule.attr("__dict__");
                mainNamespace["sys"]     = py::module_::import("sys");
                mainNamespace["mobase"]  = py::module_::import("mobase");

                mo2::python::configure_python_stream();
                mo2::python::configure_python_logging(mainNamespace["mobase"]);
                return true;
            } catch (const py::error_already_set& ex) {
                MOBase::log::error("failed to init python: {}", ex.what());
                return false;
            }
        }

    }  // namespace

    extern "C" __declspec(dllexport) void mo2PythonPreinitStart()
    {
        int expected = 0;
        if (!g_PreinitState.compare_exchange_strong(expected, 1)) {
            return;  // already started or done
        }
        if (Py_IsInitialized()) {
            g_PreinitState.store(2);
            return;
        }
        try {
            g_PreinitThread = std::thread(preinitThreadProc);
        } catch (const std::exception& ex) {
            MOBase::log::error("failed to start python preinit thread: {}", ex.what());
            g_PreinitState.store(3);
        }
    }

    /**
     *
     */
    class PythonRunner : public IPythonRunner {

    public:
        PythonRunner()  = default;
        ~PythonRunner() = default;

        QList<QObject*> load(const QString& identifier) override;
        void unload(const QString& identifier) override;

        bool initialize(std::vector<std::filesystem::path> const& pythonPaths) override;
        void addDllSearchPath(std::filesystem::path const& dllPath) override;
        bool isInitialized() const override;

    private:
        /**
         * @brief Ensure that the given folder is in sys.path.
         */
        void ensureFolderInPath(QString folder);

    private:
        // for each "identifier" (python file or python module folder), contains the
        // list of python objects - this does not keep the objects alive, it simply used
        // to unload plugins
        std::unordered_map<QString, std::vector<py::handle>> m_PythonObjects;
    };

    std::unique_ptr<IPythonRunner> createPythonRunner()
    {
        return std::make_unique<PythonRunner>();
    }

    bool PythonRunner::initialize(std::vector<std::filesystem::path> const& pythonPaths)
    {
        // we only initialize Python once for the whole lifetime of the program, even if
        // MO2 is restarted and the proxy or PythonRunner objects are deleted and
        // recreated, Python is not re-initialized
        //
        // in an ideal world, we would initialize Python here (or in the constructor)
        // and then finalize it in the destructor
        //
        // unfortunately, many library, including PyQt6, do not handle properly
        // re-initializing the Python interpreter, so we cannot do that and we keep the
        // interpreter alive
        //

        // Early start: mo2PythonPreinitStart() (called by the organizer after the
        // splash is shown) may already have initialized the bare interpreter on a
        // worker thread. Join it and finish the Python-level setup here on the main
        // thread, which is allowed to touch Python objects/Qt.
        if (g_PreinitState.load() != 0) {
            joinPreinit();
            if (Py_IsInitialized()) {
                g_PostInitDone = true;
                return g_PreinitState.load() == 2;
            }
            // the preinit thread failed before initializing: use the regular path
        } else if (Py_IsInitialized()) {
            return true;
        }

        try {
            static const char* argv0 = "ModOrganizer.exe";

            // set the module search paths
            //
            auto paths = pythonPaths;
            if (paths.empty()) {

                // while it is possible to use config.pythonpath_env, it requires
                // config.use_environment, which brings other stuffs in and might not be
                // what we want, so simply parsing the path ourselve
                //
                if (auto* pythonPath = std::getenv("PYTHONPATH")) {
                    for (auto& path : QString::fromStdString(pythonPath).split(";")) {
                        paths.push_back(
                            std::filesystem::path{path.trimmed().toStdWString()});
                    }
                }
            }

            PyConfig config;
            PyConfig_InitIsolatedConfig(&config);

            // from PyBind11
            config.parse_argv              = 0;
            config.install_signal_handlers = 0;

            // from MO2
            config.site_import        = 1;
            config.optimization_level = 2;

            // set paths to configuration
            if (!paths.empty()) {
                config.module_search_paths_set = 1;
                for (auto const& path : paths) {
                    PyWideStringList_Append(&config.module_search_paths,
                                            absolute(path).native().c_str());
                }
            }

            py::initialize_interpreter(&config, 1, &argv0, true);

            if (!Py_IsInitialized()) {
                MOBase::log::error(
                    "failed to init python: failed to initialize interpreter.");

                if (PyGILState_Check()) {
                    PyEval_SaveThread();
                }

                return false;
            }

            if (!postInitImports()) {
                return false;
            }
            g_PostInitDone = true;

            // we need to release the GIL here - which is what this does
            //
            // when Python is initialized, the GIl is acquired, and if it is not
            // release, trying to acquire it on a different thread will deadlock
            PyEval_SaveThread();

            return true;
        }
        catch (const py::error_already_set& ex) {
            MOBase::log::error("failed to init python: {}", ex.what());
            return false;
        }
    }

    void PythonRunner::addDllSearchPath(std::filesystem::path const& dllPath)
    {
        py::gil_scoped_acquire lock;
        py::module_::import("os").attr("add_dll_directory")(absolute(dllPath));
    }

    void PythonRunner::ensureFolderInPath(QString folder)
    {
        py::module_ sys  = py::module_::import("sys");
        py::list sysPath = sys.attr("path");

        // Converting to QStringList for Qt::CaseInsensitive and because .index()
        // raise an exception:
        const QStringList currentPath = sysPath.cast<QStringList>();
        if (!currentPath.contains(folder, Qt::CaseInsensitive)) {
            sysPath.insert(0, folder);
        }
    }

    QList<QObject*> PythonRunner::load(const QString& identifier)
    {
        py::gil_scoped_acquire lock;

        // `pluginName` can either be a python file (single-file plugin or a folder
        // (whole module).
        //
        // For whole module, we simply add the parent folder to path, then we load
        // the module with a simple py::import, and we retrieve the associated
        // __dict__ from which we extract either createPlugin or createPlugins.
        //
        // For single file, we need to use py::eval_file, and we will use the
        // context (global variables) from __main__ (already contains mobase, and
        // other required module). Since the context is shared between called of
        // `instantiate`, we need to make sure to remove createPlugin(s) from
        // previous call.
        try {

            // dictionary that will contain createPlugin() or createPlugins().
            py::dict moduleDict;

            if (identifier.endsWith(".py")) {
                py::object mainModule = py::module_::import("__main__");

                // make a copy, otherwise we might end up calling the createPlugin() or
                // createPlugins() function multiple time
                py::dict moduleNamespace = mainModule.attr("__dict__").attr("copy")();

                // Single-file plugins may import sibling modules in the same
                // plugins folder (e.g. FNISPatches.py imports FNISTool). Add
                // the script's directory to sys.path before evaluating it.
                ensureFolderInPath(QFileInfo(identifier).absolutePath());

                std::string temp = ToString(identifier);
                py::eval_file(temp, moduleNamespace).is_none();
                moduleDict = moduleNamespace;
            }
            else {
                // Retrieve the module name:
                QStringList parts      = identifier.split("/");
                std::string moduleName = ToString(parts.takeLast());
                ensureFolderInPath(parts.join("/"));

                // check if the module is already loaded
                py::dict modules = py::module_::import("sys").attr("modules");
                if (modules.contains(moduleName)) {
                    py::module_ prev = modules[py::str(moduleName)];
                    py::module_(prev).reload();
                    moduleDict = prev.attr("__dict__");
                }
                else {
                    moduleDict =
                        py::module_::import(moduleName.c_str()).attr("__dict__");
                }
            }

            if (py::len(moduleDict) == 0) {
                MOBase::log::error("No plugins found in {}.", identifier);
                return {};
            }

            // Create the plugins:
            std::vector<py::object> plugins;

            if (moduleDict.contains("createPlugin")) {
                plugins.push_back(moduleDict["createPlugin"]());
            }
            else if (moduleDict.contains("createPlugins")) {
                py::object pyPlugins = moduleDict["createPlugins"]();
                if (!py::isinstance<py::sequence>(pyPlugins)) {
                    MOBase::log::error(
                        "Plugin {}: createPlugins must return a sequence.", identifier);
                }
                else {
                    py::sequence pyList(pyPlugins);
                    size_t nPlugins = pyList.size();
                    for (size_t i = 0; i < nPlugins; ++i) {
                        plugins.push_back(pyList[i]);
                    }
                }
            }
            else {
                MOBase::log::error("Plugin {}: missing a createPlugin(s) function.",
                                   identifier);
            }

            // If we have no plugins, there was an issue, and we already logged the
            // problem:
            if (plugins.empty()) {
                return QList<QObject*>();
            }

            QList<QObject*> allInterfaceList;

            for (py::object pluginObj : plugins) {

                // save to be able to unload it
                m_PythonObjects[identifier].push_back(pluginObj);

                QList<QObject*> interfaceList = py::module_::import("mobase.private")
                                                    .attr("extract_plugins")(pluginObj)
                                                    .cast<QList<QObject*>>();

                if (interfaceList.isEmpty()) {
                    MOBase::log::error("Plugin {}: no plugin interface implemented.",
                                       identifier);
                }

                // Append the plugins to the main list:
                allInterfaceList.append(interfaceList);
            }

            return allInterfaceList;
        }
        catch (const py::error_already_set& ex) {
            MOBase::log::error("Failed to import plugin from {}.", identifier);
            throw pyexcept::PythonError(ex);
        }
    }

    void PythonRunner::unload(const QString& identifier)
    {
        auto it = m_PythonObjects.find(identifier);
        if (it != m_PythonObjects.end()) {

            py::gil_scoped_acquire lock;

            if (!identifier.endsWith(".py")) {

                // At this point, the identifier is the full path to the module.
                QDir folder(identifier);

                // We want to "unload" (remove from sys.modules) modules that come
                // from this plugin (whose __path__ points under this module,
                // including the module of the plugin itself).
                py::object sys   = py::module_::import("sys");
                py::dict modules = sys.attr("modules");
                py::list keys    = modules.attr("keys")();
                for (std::size_t i = 0; i < py::len(keys); ++i) {
                    py::object mod = modules[keys[i]];
                    if (PyObject_HasAttrString(mod.ptr(), "__path__")) {
                        QString mpath =
                            mod.attr("__path__")[py::int_(0)].cast<QString>();

                        if (!folder.relativeFilePath(mpath).startsWith("..")) {
                            // If the path is under identifier, we need to unload
                            // it.
                            log::debug("Unloading module {} from {} for {}.",
                                       keys[i].cast<std::string>(), mpath, identifier);

                            PyDict_DelItem(modules.ptr(), keys[i].ptr());
                        }
                    }
                }
            }

            // Boost.Python does not handle cyclic garbace collection, so we need to
            // release everything hold by the objects before deleting the objects
            // themselves (done when erasing from m_PythonObjects).
            for (auto& obj : it->second) {
                obj.attr("__dict__").attr("clear")();
            }

            log::debug("Deleting {} python objects for {}.", it->second.size(),
                       identifier);
            m_PythonObjects.erase(it);
        }
    }

    bool PythonRunner::isInitialized() const
    {
        return Py_IsInitialized() != 0;
    }

}  // namespace mo2::python
