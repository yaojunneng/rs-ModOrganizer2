#include "modlistversiondelegate.h"

#include <QApplication>
#include <QStyle>
#include <QTextLayout>
#include <QTextOption>
#include <QtMath>

#include "log.h"
#include "modinfo.h"
#include "modlist.h"
#include "modlistview.h"
#include "settings.h"

using namespace MOBase;

ModListVersionDelegate::ModListVersionDelegate(ModListView* view, Settings& settings)
    : QItemDelegate(view), m_view(view), m_settings(settings),
      m_UpdateIcon(QStringLiteral(":/MO/gui/update_available")),
      m_DowngradeIcon(QStringLiteral(":/MO/gui/warning")),
      m_DateIcon(QStringLiteral(":/MO/gui/version_date"))
{}

QSize ModListVersionDelegate::sizeHint(const QStyleOptionViewItem& option,
                                   const QModelIndex& index) const
{
  // Row-height queries (option.rect.width() == -1) happen once per layout and
  // need the exact QItemDelegate metrics. Column width hints call this once per
  // row: QItemDelegate::sizeHint asks the model for DecorationRole, which builds
  // a fresh QIcon from the resource for every row (~85 ms across 778 rows on
  // V3). Compute the same width from the cached icons and one text layout.
  if (option.rect.width() < 0) {
    return QItemDelegate::sizeHint(option, index);
  }

  const QVariant value = index.data(Qt::SizeHintRole);
  if (value.isValid()) {
    return qvariant_cast<QSize>(value);
  }

  const QVariant display = index.data(Qt::DisplayRole);
  if (!display.isValid() || display.isNull() || display.userType() != QMetaType::QString) {
    return QItemDelegate::sizeHint(option, index);
  }
  const QString text = display.toString();
  if (text.contains(u'\n') || text.contains(u'\r')) {
    return QItemDelegate::sizeHint(option, index);
  }

  const QFont font = qvariant_cast<QFont>(index.data(Qt::FontRole)).resolve(option.font);
  const int margin =
      QApplication::style()->pixelMetric(QStyle::PM_FocusFrameHMargin, nullptr, nullptr) + 1;

  // Same single-line measurement as QItemDelegate::textRectangle()/doTextLayout():
  // QTextLine::naturalTextWidth() is a couple of pixels wider than
  // QFontMetricsF::horizontalAdvance() for some strings, so use the layout
  // itself. The expensive part of QItemDelegate::sizeHint was the per-row
  // QIcon construction from the DecorationRole (handled below).
  QTextOption textOption;
  textOption.setWrapMode(QTextOption::WordWrap);
  QTextLayout textLayout;
  textLayout.setTextOption(textOption);
  textLayout.setFont(font);
  textLayout.setText(text);
  qreal layoutHeight = 0;
  qreal textWidth    = 0;
  textLayout.beginLayout();
  for (;;) {
    QTextLine line = textLayout.createLine();
    if (!line.isValid()) {
      break;
    }
    line.setLineWidth(1e9);
    line.setPosition(QPointF(0, layoutHeight));
    layoutHeight += line.height();
    textWidth = qMax(textWidth, line.naturalTextWidth());
  }
  textLayout.endLayout();

  int width = qCeil(textWidth) + 4 * margin;
  int height = qCeil(layoutHeight);

  // Replicate the DecorationRole of ModList::data() for the version column
  // without building a fresh QIcon from the resource for every row (that
  // alone cost ~85 ms across 778 rows for sizeHintForColumn).
  const QVariant modIndexValue = index.data(ModList::IndexRole);
  if (modIndexValue.isValid()) {
    if (auto info = ModInfo::getByIndex(modIndexValue.toInt()); info) {
      const QIcon* icon = nullptr;
      if (info->updateAvailable()) {
        icon = &m_UpdateIcon;
      } else if (info->downgradeAvailable()) {
        icon = &m_DowngradeIcon;
      } else if (info->version().scheme() == VersionInfo::SCHEME_DATE) {
        icon = &m_DateIcon;
      }
      if (icon != nullptr && !icon->isNull()) {
        const QSize iconSize = icon->actualSize(option.decorationSize, QIcon::Normal, QIcon::Off);
        width += iconSize.width() + 2 * margin;
        height = qMax(height, iconSize.height());
      }
    }
  }

  return QSize(width, height);
}

void ModListVersionDelegate::paint(QPainter* painter,
                                   const QStyleOptionViewItem& option,
                                   const QModelIndex& index) const
{
  m_view->itemDelegate()->paint(painter, option, index);

  if (m_view->hasCollapsibleSeparators() && m_view->model()->hasChildren(index) &&
      m_settings.interface().collapsibleSeparatorsIcons(ModList::COL_VERSION) &&
      !m_view->isExpanded(index.sibling(index.row(), 0))) {
    auto* model = m_view->model();

    bool downgrade = false, upgrade = false;

    for (int i = 0; i < model->rowCount(index); ++i) {
      const auto mIndex =
          model->index(i, index.column(), index).data(ModList::IndexRole);
      if (mIndex.isValid()) {
        auto info = ModInfo::getByIndex(mIndex.toInt());
        downgrade = downgrade || info->downgradeAvailable();
        upgrade   = upgrade || info->updateAvailable();
      }
    }

    const int margin =
        m_view->style()->pixelMetric(QStyle::PM_FocusFrameHMargin, nullptr, m_view) + 1;

    QStyleOptionViewItem opt(option);
    const int sz =
        m_view->style()->pixelMetric(QStyle::PM_SmallIconSize, nullptr, m_view);
    opt.decorationSize      = QSize(sz, sz);
    opt.decorationAlignment = Qt::AlignCenter;

    if (upgrade) {
      QIcon icon(":/MO/gui/update_available");
      QPixmap pixmap = decoration(opt, icon);

      QSize pm = icon.actualSize(opt.decorationSize);
      pm.rwidth() += 2 * margin;
      opt.rect.setRect(opt.rect.x(), opt.rect.y(), pm.width(), opt.rect.height());
      drawDecoration(painter, opt, opt.rect, pixmap);

      // add margin for next icon (if any)
      opt.rect.adjust(opt.decorationSize.width() + margin, 0, 0, 0);
    }

    if (downgrade) {
      QIcon icon(":/MO/gui/warning");
      QPixmap pixmap = decoration(opt, icon);

      QSize pm = icon.actualSize(opt.decorationSize);
      pm.rwidth() += 2 * margin;
      opt.rect.setRect(opt.rect.x(), opt.rect.y(), pm.width(), opt.rect.height());

      drawDecoration(painter, opt, opt.rect, pixmap);
    }
  }
}
