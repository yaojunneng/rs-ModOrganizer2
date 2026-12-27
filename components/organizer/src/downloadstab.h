#ifndef MODORGANIZER_DOWNLOADTAB_INCLUDED
#define MODORGANIZER_DOWNLOADTAB_INCLUDED

#include <filterwidget.h>

namespace Ui
{
class MainWindow;
}
class OrganizerCore;
class DownloadListView;

class DownloadsTab : public QObject
{
  Q_OBJECT;

public:
  DownloadsTab(OrganizerCore& core, Ui::MainWindow* ui);

  void update();
  // populate the downloads list the first time it is actually needed
  void refreshIfNeeded();

private:
  struct DownloadsTabUi
  {
    QPushButton* refresh;
    DownloadListView* list;
    QCheckBox* showHidden;
    QLineEdit* filter;
  };

  OrganizerCore& m_core;
  DownloadsTabUi ui;
  MOBase::FilterWidget m_filter;
  bool m_ListLoaded = false;

  void refresh();
  void resumeDownload(int downloadIndex);
};

#endif  // MODORGANIZER_DOWNLOADTAB_INCLUDED
