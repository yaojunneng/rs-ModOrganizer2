/*
Copyright (C) 2012 Sebastian Herbord. All rights reserved.

This file is part of Mod Organizer.

Mod Organizer is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Mod Organizer is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Mod Organizer.  If not, see <http://www.gnu.org/licenses/>.
*/

#ifndef NEXUSVIEW_H
#define NEXUSVIEW_H

class QEvent;
class QUrl;
class QWidget;
#include <QWebEnginePage>
#include <QWebEngineView>
#include <functional>

/**
 * @brief web view used to display a nexus page
 **/
// Q_OBJECT is intentionally omitted: the moc output for a subclass would
// reference QWebEngineView::staticMetaObject (a data import), which prevents
// delay-loading Qt6WebEngineWidgets.dll (see main.cpp / CMakeLists.txt).
// The few signals this class had are plain callbacks now.
class BrowserView : public QWebEngineView
{
public:
  explicit BrowserView(QWidget* parent = 0);

  // emitted when the user opens a new window to be displayed in another tab
  std::function<void(BrowserView* newView)> onInitTab;
  // Ctrl-f was pressed. The containing dialog should activate its find-facility
  std::function<void()> onStartFind;
  // F3 was pressed. The containing dialog should search again
  std::function<void()> onFindAgain;

protected:
  virtual QWebEngineView* createWindow(QWebEnginePage::WebWindowType type);

  virtual bool eventFilter(QObject* obj, QEvent* event);

private:
  QString m_FindPattern;
  bool m_MiddleClick;
};

#endif  // NEXUSVIEW_H
