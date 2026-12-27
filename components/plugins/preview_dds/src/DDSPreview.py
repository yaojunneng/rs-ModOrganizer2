from __future__ import annotations

import sys

if "mobase" not in sys.modules:
    import mobase

_impl = None


def _load_impl():
    global _impl
    if _impl is None:
        import importlib.util
        import os
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "data", "DDSPreviewImpl.py")
        spec = importlib.util.spec_from_file_location("DDSPreviewImpl", path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        _impl = module
    return _impl


class DDSPreview(mobase.IPluginPreview):

    def __init__(self):
        super().__init__()
        self.__organizer = None
        self.options = None
        self.channelManager = None

    def init(self, organizer: mobase.IOrganizer):
        self.__organizer = organizer
        self.options = None
        self.channelManager = None
        return True

    def _ensure_options(self):
        impl = _load_impl()
        if self.options is None:
            savedColour = impl.QColor(self.pluginSetting("background r"),
                                      self.pluginSetting("background g"),
                                      self.pluginSetting("background b"),
                                      self.pluginSetting("background a"))
            try:
                savedChannels = impl.ColourChannels[self.pluginSetting("channels")]
            except KeyError:
                savedChannels = impl.ColourChannels.RGBA
            self.options = impl.DDSOptions(savedColour)
            self.channelManager = impl.DDSChannelManager(savedChannels)
            self.channelManager.setChannels(self.options, savedChannels)
        return impl

    def pluginSetting(self, name):
        return self.__organizer.pluginSetting(self.name(), name)

    def setPluginSetting(self, name, value):
        self.__organizer.setPluginSetting(self.name(), name, value)

    def name(self):
        return "DDS Preview Plugin"

    def author(self):
        return "AnyOldName3"

    def description(self):
        return self.tr("Lets you preview DDS files by actually uploading them to the GPU.")

    def version(self):
        return mobase.VersionInfo(1, 0, 1, 0)

    def settings(self):
        return [mobase.PluginSetting("log gl errors", self.tr(
            "If enabled, log OpenGL errors and debug messages. May decrease performance."), False),
                mobase.PluginSetting("background r", self.tr("Red channel of background colour"), 0),
                mobase.PluginSetting("background g", self.tr("Green channel of background colour"), 0),
                mobase.PluginSetting("background b", self.tr("Blue channel of background colour"), 0),
                mobase.PluginSetting("background a", self.tr("Alpha channel of background colour"), 0),
                mobase.PluginSetting("channels", self.tr("The colour channels that are displayed."),
                                     "RGBA")]

    def supportedExtensions(self) -> set[str]:
        return {"dds"}

    def supportsArchives(self) -> bool:
        return True

    def genFilePreview(self, fileName: str, maxSize) -> "QWidget":
        impl = self._ensure_options()
        return self.previewFromDDSFile(impl.DDSFile.fromFile(fileName))

    def genDataPreview(self, fileData: bytes, fileName: str, maxSize) -> "QWidget":
        impl = self._ensure_options()
        return self.previewFromDDSFile(impl.DDSFile(fileData, fileName))

    def previewFromDDSFile(self, ddsFile) -> "QWidget":
        impl = self._ensure_options()
        return impl.make_preview(self, ddsFile)

    def tr(self, text):
        try:
            from PyQt6.QtCore import QCoreApplication
            return QCoreApplication.translate("DDSPreview", text)
        except Exception:
            return text


def createPlugin():
    return DDSPreview()
