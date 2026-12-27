#include "datatab.h"
#include "filetree.h"
#include "filetreemodel.h"
#include "messagedialog.h"
#include "organizercore.h"
#include "settings.h"
#include "ui_mainwindow.h"
#include <log.h>
#include <report.h>

using namespace MOShared;
using namespace MOBase;

// in mainwindow.cpp
QString UnmanagedModName();

DataTab::DataTab(OrganizerCore& core, PluginContainer& pc, QWidget* parent,
                 Ui::MainWindow* mwui)
    : m_core(core), m_pluginContainer(pc), m_parent(parent),
      ui{mwui->tabWidget,
         mwui->dataTab,
         mwui->dataTabRefresh,
         mwui->dataTree,
         mwui->dataTabShowOnlyConflicts,
         mwui->dataTabShowFromArchives},
      m_needUpdate(true), m_settings(nullptr), m_filterEdit(mwui->dataTabFilter)
{
  // The FileTree (and its IconFetcher, which initializes the shell file/folder
  // icons) is created lazily in ensureTree() when the Data tab is first
  // activated; constructing it here cost ~80 ms on every startup even though
  // the tab is hidden most of the time.
  //
  // The filter widget wraps the view's model, so it is set up in ensureTree()
  // after the FileTree has installed its model.

  connect(&m_filter, &FilterWidget::aboutToChange, [&] {
    ensureFullyLoaded();
  });

  connect(ui.refresh, &QPushButton::clicked, [&] {
    onRefresh();
  });

  connect(ui.conflicts, &QCheckBox::toggled, [&] {
    onConflicts();
  });

  connect(ui.archives, &QCheckBox::toggled, [&] {
    onArchives();
  });

}

void DataTab::ensureTree()
{
  if (m_filetree) {
    return;
  }

  auto t0 = std::chrono::steady_clock::now();
  m_filetree.reset(new FileTree(m_core, m_pluginContainer, ui.tree));

  // set up the filter now that the view has a model to wrap
  m_filter.setUseSourceSort(true);
  m_filter.setFilterColumn(FileTreeModel::FileName);
  m_filter.setEdit(m_filterEdit);
  m_filter.setList(ui.tree);
  m_filter.setUpdateDelay(true);
  if (auto* m = m_filter.proxyModel()) {
    m->setDynamicSortFilter(false);
  }

  if (m_settings != nullptr) {
    m_settings->geometry().restoreState(ui.tree->header());
  }

  // apply the saved view options now that the model exists
  {
    using M = FileTreeModel;
    M::Flags flags = M::NoFlags;
    if (ui.conflicts->isChecked()) {
      flags |= M::ConflictsOnly | M::PruneDirectories;
    }
    if (ui.archives->isChecked()) {
      flags |= M::Archives;
    }
    m_filetree->model()->setFlags(flags);
  }

  connect(m_filetree.get(), &FileTree::executablesChanged, this,
          &DataTab::executablesChanged);

  connect(m_filetree.get(), &FileTree::originModified, this, &DataTab::originModified);

  connect(m_filetree.get(), &FileTree::displayModInformation, this,
          &DataTab::displayModInformation);

  log::debug("DataTab::ensureTree created the FileTree in {:.0f} ms",
             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                 .count());
}

void DataTab::saveState(Settings& s) const
{
  s.geometry().saveState(ui.tree->header());
  s.widgets().saveChecked(ui.conflicts);
  s.widgets().saveChecked(ui.archives);
}

void DataTab::restoreState(const Settings& s)
{
  // the tree model is created lazily in ensureTree(); remember the settings
  // so the header state can be restored once the model exists
  m_settings = &s;

  // prior to 2.3, the list was not sortable, and this remembered in the
  // widget state, for whatever reason
  ui.tree->setSortingEnabled(true);

  // the toggled handlers call updateOptions()/updateTree(), which would
  // create the tree right away; ensureTree() applies the checked state itself
  QSignalBlocker conflictsBlocker(ui.conflicts);
  QSignalBlocker archivesBlocker(ui.archives);
  s.widgets().restoreChecked(ui.conflicts);
  s.widgets().restoreChecked(ui.archives);
}

void DataTab::activated()
{
  ensureTree();

  if (m_needUpdate) {
    updateTree();
  }
}

bool DataTab::isActive() const
{
  return ui.tabs->currentWidget() == ui.tab;
}

void DataTab::onRefresh()
{
  ensureTree();

  if (QGuiApplication::keyboardModifiers() & Qt::ShiftModifier) {
    m_filetree->model()->setEnabled(false);
    m_filetree->clear();
  }

  m_core.refreshDirectoryStructure();
}

void DataTab::updateTree()
{
  if (isActive()) {
    doUpdateTree();
  } else {
    m_needUpdate = true;
  }
}

void DataTab::doUpdateTree()
{
  ensureTree();
  m_filetree->model()->setEnabled(true);
  m_filetree->refresh();

  if (!m_filter.empty()) {
    ensureFullyLoaded();

    if (auto* m = m_filter.proxyModel()) {
      m->invalidate();
    }
  }

  m_needUpdate = false;
}

void DataTab::ensureFullyLoaded()
{
  ensureTree();
  if (!m_filetree->fullyLoaded()) {
    m_filter.setFilteringEnabled(false);
    m_filetree->ensureFullyLoaded();
    m_filter.setFilteringEnabled(true);
  }
}

void DataTab::onConflicts()
{
  updateOptions();
}

void DataTab::onArchives()
{
  updateOptions();
}

void DataTab::updateOptions()
{
  if (!m_filetree) {
    // The tree has not been created yet; ensureTree() applies the checkbox
    // states when the Data tab is first opened
    return;
  }

  using M = FileTreeModel;

  M::Flags flags = M::NoFlags;

  if (ui.conflicts->isChecked()) {
    flags |= M::ConflictsOnly | M::PruneDirectories;
  }

  if (ui.archives->isChecked()) {
    flags |= M::Archives;
  }

  m_filetree->model()->setFlags(flags);
  updateTree();
}
