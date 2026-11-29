//
// AirPodsWindows - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.
//

#pragma once

#include <QStackedWidget>

namespace Gui {

// QStackedWidget reports the tallest page to the layout system, so the settings
// QScrollArea keeps the scroll range of the longest page (Functional) on every
// page. The stack is therefore the scroll area's widget itself (no wrapper
// layout, whose item cache would pin the height-for-width of whichever page was
// measured first), and all hints delegate to the visible page.
class PageStack : public QStackedWidget
{
public:
    explicit PageStack(QWidget *parent = nullptr) : QStackedWidget(parent)
    {
        connect(this, &QStackedWidget::currentChanged, this, [this] { updateGeometry(); });
    }

    QSize sizeHint() const override
    {
        return currentWidget() ? currentWidget()->sizeHint() : QStackedWidget::sizeHint();
    }

    QSize minimumSizeHint() const override
    {
        return currentWidget() ? currentWidget()->minimumSizeHint()
                               : QStackedWidget::minimumSizeHint();
    }

    bool hasHeightForWidth() const override
    {
        return currentWidget() ? currentWidget()->hasHeightForWidth()
                               : QStackedWidget::hasHeightForWidth();
    }

    int heightForWidth(int width) const override
    {
        return currentWidget() ? currentWidget()->heightForWidth(width)
                               : QStackedWidget::heightForWidth(width);
    }
};

} // namespace Gui
