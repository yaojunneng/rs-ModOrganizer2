#ifndef MODLISTVERSIONDELEGATE_H
#define MODLISTVERSIONDELEGATE_H

#include <QIcon>
#include <QStyledItemDelegate>

class ModListView;
class Settings;

class ModListVersionDelegate : public QItemDelegate
{
public:
  ModListVersionDelegate(ModListView* view, Settings& settings);

  void paint(QPainter* painter, const QStyleOptionViewItem& option,
             const QModelIndex& index) const override;
  QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;

private:
  ModListView* m_view;
  Settings& m_settings;
  QIcon m_UpdateIcon;
  QIcon m_DowngradeIcon;
  QIcon m_DateIcon;
};

#endif
