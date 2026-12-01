#include "pch.h"
#include <algorithm>
#include <climits>
#include <cstdlib>
#include "../include/Label.h"
#include "../include/WinBase.h"
#include "../include/Text.h"
#include "../include/ScrollerBox.h"
#include "../include/Util.h"

namespace Ling {

    Label::Label(WinBase* win) : Node(win)
    {
        // 默认让 Text 在容器内居中；使用者可通过 Node::setJustify/setAlign 覆盖。
        text = makeChild<Text>();

        auto weakThis = getWeakThis();
        downTok = win->onMouseDown.add([this, weakThis](POINT pos, bool isRight) {
            if (!weakThis.lock()) return;
            onDown(pos, isRight);
        });
        upTok = win->onMouseUp.add([this, weakThis](POINT pos, bool isRight) {
            if (!weakThis.lock()) return;
            onUp(pos, isRight);
        });
    }

    Label::~Label()
    {
        if (dragging && win && GetCapture() == win->hwnd) {
            ReleaseCapture();
        }
        if (win) {
            if (downTok.value)   win->onMouseDown.remove(downTok);
            if (moveTok.value)   win->onMouseMove.remove(moveTok);
            if (upTok.value)     win->onMouseUp.remove(upTok);
            if (keyTok.value)    win->onKeyDown.remove(keyTok);
            if (cursorTok.value) win->onCursor.remove(cursorTok);
        }
    }

    std::wstring Label::getText()
    {
        return text->getText();
    }

    void Label::setText(const std::wstring& s)
    {
        clearSelection();
        text->setText(s);
    }

    void Label::setFontSize(float v)                                 { text->setFontSize(v); }
    void Label::setFontFamily(const std::wstring& f)                 { text->setFontFamily(f); }
    void Label::setFontWeight(int weight)                            { text->setFontWeight(weight); }
    void Label::setColor(Color c)                                    { text->setColor(c); }
    void Label::setTextRangeColor(int start, int end, Color color)   { text->setTextRangeColor(start, end, color); }

    void Label::setSelectable(bool val)
    {
        if (selectable == val) return;
        selectable = val;
        if (selectable) {
            ensureInteractiveHooks();
        }
        else {
            if (dragging && win && GetCapture() == win->hwnd) {
                ReleaseCapture();
            }
            dragging = false;
            clearSelection();
        }
    }

    void Label::setHandCursor(bool val)
    {
        if (handCursor == val) return;
        handCursor = val;
        if (handCursor) {
            ensureInteractiveHooks();
        }
    }

    void Label::ensureInteractiveHooks()
    {
        if (!win) return;
        auto weakThis = getWeakThis();
        if (!moveTok.value) {
            moveTok = win->onMouseMove.add([this, weakThis](POINT pos) {
                if (!weakThis.lock()) return;
                onMove(pos);
            });
        }
        if (!keyTok.value) {
            keyTok = win->onKeyDown.add([this, weakThis](UINT key) {
                if (!weakThis.lock()) return;
                onKey(key);
            });
        }
        if (!cursorTok.value) {
            cursorTok = win->onCursor.add([this, weakThis](bool* handled) {
                if (!weakThis.lock()) return;
                onCursorEvent(handled);
            });
        }
    }

    bool Label::isVisibleInTree()
    {
        for (Node* p = this; p; p = p->parent) {
            if (!p->visual || !p->visual.IsVisible()) return false;
        }
        return true;
    }

    float Label::ancestorScrollY() const
    {
        float sy = 0.f;
        for (Node* p = parent; p; p = p->parent) {
            if (auto* sb = dynamic_cast<ScrollerBox*>(p)) {
                sy += sb->getScrollY();
            }
        }
        return sy;
    }

    void Label::clearSelection()
    {
        selAnchor = 0;
        selFocus = 0;
        if (text) text->setSelection(0, 0);
    }

    void Label::onDown(POINT pos, bool isRight)
    {
        if (isRight) return;
        if (!selectable && !onTextClick) return;
        if (!isVisibleInTree() || !isPosIn(pos)) {
            if (selectable && selAnchor != selFocus) {
                clearSelection();
            }
            return;
        }
        pressed = true;
        pressPos = pos;
        if (selectable && text) {
            const float lx = static_cast<float>(pos.x) - text->x;
            const float ly = static_cast<float>(pos.y) + ancestorScrollY() - text->y;
            const int idx = text->hitTestCaret(lx, ly);
            selAnchor = idx;
            selFocus = idx;
            text->setSelection(0, 0);
            dragging = true;
            if (win && win->hwnd) SetCapture(win->hwnd);
        }
    }

    void Label::onMove(POINT pos)
    {
        if (dragging) {
            if (pos.x != INT_MAX && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0) {
                dragging = false;
                pressed = false;
                if (win && GetCapture() == win->hwnd) ReleaseCapture();
                return;
            }
            if (selectable && text && pos.x != INT_MAX && pos.y != INT_MAX) {
                const float lx = static_cast<float>(pos.x) - text->x;
                const float ly = static_cast<float>(pos.y) + ancestorScrollY() - text->y;
                const int idx = text->hitTestCaret(lx, ly);
                if (idx != selFocus) {
                    selFocus = idx;
                    text->setSelection((std::min)(selAnchor, selFocus), (std::max)(selAnchor, selFocus));
                }
            }
            return;
        }
        isHover = isVisibleInTree() && isPosIn(pos);
    }

    void Label::onUp(POINT pos, bool isRight)
    {
        if (isRight) return;
        if (dragging) {
            dragging = false;
            if (win && GetCapture() == win->hwnd) {
                ReleaseCapture();
            }
        }
        if (!pressed) return;
        pressed = false;
        if (pos.x == INT_MAX || pos.y == INT_MAX) return;

        const int dx = std::abs(pos.x - pressPos.x);
        const int dy = std::abs(pos.y - pressPos.y);
        if (dx <= 4 && dy <= 4) {
            if (selectable) {
                clearSelection();
            }
            if (onTextClick && text) {
                const float lx = static_cast<float>(pos.x) - text->x;
                const float ly = static_cast<float>(pos.y) + ancestorScrollY() - text->y;
                bool isInside = false;
                const int hitIdx = text->hitTestChar(lx, ly, &isInside);
                if (isInside) {
                    onTextClick(this, hitIdx);
                }
            }
        }
    }

    void Label::onKey(UINT key)
    {
        if (!selectable || !text) return;
        if (selAnchor == selFocus) return;
        if (key == 'C' && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
            const std::wstring s = text->getText();
            const int len = static_cast<int>(s.length());
            const int a = std::clamp((std::min)(selAnchor, selFocus), 0, len);
            const int b = std::clamp((std::max)(selAnchor, selFocus), 0, len);
            if (b > a) {
                Util::setTextToClipboard(s.substr(static_cast<size_t>(a), static_cast<size_t>(b - a)));
            }
        }
    }

    void Label::onCursorEvent(bool* handled)
    {
        if (handled && *handled) return;
        if (!selectable && !handCursor) return;
        if (!isVisibleInTree()) return;
        bool over = dragging;
        if (!over && win && win->hwnd) {
            POINT p{};
            if (GetCursorPos(&p) && ScreenToClient(win->hwnd, &p)) {
                over = isPosIn(p);
            }
            else {
                over = isHover;
            }
        }
        if (!over) return;
        SetCursor(LoadCursor(nullptr, handCursor ? IDC_HAND : IDC_IBEAM));
        if (handled) *handled = true;
    }
}
