#include "pch.h"
#include <algorithm>
#include <cfloat>
#include <climits>
#include <cmath>
#include <imm.h>
#include <vector>
#include "../include/TextBox.h"
#include "../include/WinBase.h"
#include "../include/Canvas.h"
#include "../include/D2D.h"
#include "../include/ScrollerBox.h"
#include "../include/Util.h"

namespace Ling {

    // 逻辑像素常量（内部乘 dpi）。
    constexpr float caretW{ 1.f };          // 光标线宽
    constexpr float scrollBarW{ 6.f };      // 滚动条宽度
    constexpr float scrollThumbMinH{ 20.f };// 滚动条滑块最小高度
    // 光标闪烁周期的半程（毫秒）：每次定时器到点翻转一次可见性。
    constexpr UINT caretBlinkMs{ 500 };
    // Tab 键插入的空格数。DWrite 的制表位与自动换行配合不好，直接换成空格更可控。
    constexpr int tabSpaces{ 4 };
    // 定时器 id 分配起点。WinBase::setTimer 内部会加 WM_APP，这里只需保证同窗口内不重复。
    constexpr UINT timerIdBase{ 0x4200 };
    // 判定"内容装不下"的容差（物理像素）。见 maxScrollY。
    constexpr float scrollEps{ 0.5f };

    TextBox::TextBox(WinBase* win) : Node(win)
    {
        // 每个实例一个独立的定时器 id。见头文件里的说明。
        static UINT idSeed{ timerIdBase };
        timerId = idSeed++;

        setWidth(240.f);
        setHeight(120.f);
        setPadding(6.f);

        canvas = Node::makeChild<Canvas>();
        // 绝对定位 + 四边 inset 全 0：Yoga 会把普通子节点摆进内边距以内，
        // 而滚动条要紧贴右边框，所以 canvas 得盖住整个边框盒。
        // 绝对定位子节点的 inset 只叠父节点的 border、不叠 padding（见 AbsoluteLayout.cpp），
        // 于是 inset 为 0 就正好是边框盒；宽高由 left/right、top/bottom 撑开，不要再设尺寸。
        canvas->setPositionType(Position::Absolute);
        canvas->setPosition(Edge::Left, 0.f);
        canvas->setPosition(Edge::Top, 0.f);
        canvas->setPosition(Edge::Right, 0.f);
        canvas->setPosition(Edge::Bottom, 0.f);
        // 必须在首次 startPaint() 之前调用。
        canvas->enableSwapChain();

        buildLayout();

        auto weakThis = getWeakThis();
        downTok   = win->onMouseDown .add([this, weakThis](POINT pos, bool isRight) { if (!weakThis.lock()) return; onDown(pos, isRight); });
        moveTok   = win->onMouseMove .add([this, weakThis](POINT pos)               { if (!weakThis.lock()) return; onMove(pos); });
        upTok     = win->onMouseUp   .add([this, weakThis](POINT pos, bool isRight) { if (!weakThis.lock()) return; onUp(pos, isRight); });
        wheelTok  = win->onMouseWheel.add([this, weakThis](POINT pos, float space)  { if (!weakThis.lock()) return; onWheel(pos, space); });
        keyTok    = win->onKeyDown   .add([this, weakThis](UINT key)                { if (!weakThis.lock()) return; onKey(key); });
        charTok   = win->onChar      .add([this, weakThis](UINT code)               { if (!weakThis.lock()) return; onCharInput(code); });
        imeTok    = win->onIME       .add([this, weakThis]()                        { if (!weakThis.lock()) return; onImeStart(); });
        cursorTok = win->onCursor    .add([this, weakThis](bool* handled)           { if (!weakThis.lock()) return; onCursorEvent(handled); });
        tickTok   = win->onTimer     .add([this, weakThis](UINT id)                 { if (!weakThis.lock()) return; onTick(id); });
        // 宿主窗口失焦时控件一并失焦，否则光标会在没焦点的窗口里继续闪（keepFocusOnWindowBlur 开启时跳过）。
        blurTok   = win->onBlur      .add([this, weakThis]() {
            if (!weakThis.lock()) return;
            if (keepFocusOnWindowBlur) return;
            blur();
        });
    }

    TextBox::~TextBox()
    {
        if (focused) win->killTimer(timerId);
        win->onMouseDown .remove(downTok);
        win->onMouseMove .remove(moveTok);
        win->onMouseUp   .remove(upTok);
        win->onMouseWheel.remove(wheelTok);
        win->onKeyDown   .remove(keyTok);
        win->onChar      .remove(charTok);
        win->onIME       .remove(imeTok);
        win->onCursor    .remove(cursorTok);
        win->onTimer     .remove(tickTok);
        win->onBlur      .remove(blurTok);
    }

    // ---- 属性 -----------------------------------------------------------------

    void TextBox::setText(const std::wstring& val)
    {
        text = val;
        buildLayout();
        // 光标夹到新文本范围内，选区一并清掉。
        caretIndex = std::clamp(caretIndex, 0, static_cast<int>(text.length()));
        selAnchor = caretIndex;
        resetCaretPos(caretIndex);
        setScrollY(scrollY);
        setScrollX(scrollX);
        win->refresh();
        onTextChanged(this, text);
    }

    std::wstring TextBox::getText()
    {
        return text;
    }

    void TextBox::setFontSize(float val)
    {
        fontSize = val;
        buildLayout();
        resetCaretPos(caretIndex);
        win->refresh();
    }

    void TextBox::setFontFamily(const std::wstring& val)
    {
        fontFamily = val;
        buildLayout();
        resetCaretPos(caretIndex);
        win->refresh();
    }

    void TextBox::setBold(bool val)
    {
        if (isBold == val) return;
        isBold = val;
        buildLayout();
        resetCaretPos(caretIndex);
        win->refresh();
    }

    void TextBox::setItalic(bool val)
    {
        if (isItalic == val) return;
        isItalic = val;
        buildLayout();
        resetCaretPos(caretIndex);
        win->refresh();
    }

    void TextBox::setAutoSize(bool val)
    {
        if (autoSize == val) return;
        autoSize = val;
        if (autoSize) scrollX = 0.f;
        // 折行宽度变了（FLT_MAX <-> contentW），layout 得重建；开启时还会顺手把尺寸写回 yoga。
        buildLayout();
        resetCaretPos(caretIndex);
        win->refresh();
    }

    void TextBox::setVerticalCenter(bool val)
    {
        if (verticalCenter == val) return;
        verticalCenter = val;
        win->refresh();
    }

    void TextBox::setColor(Color val)
    {
        color = val;
        // 没单独指定光标色时，光标跟着文字色走。
        if (!hasCaretColor) caretColor = val;
        win->refresh();
    }

    void TextBox::setCaretColor(Color val)
    {
        caretColor = val;
        hasCaretColor = true;
        win->refresh();
    }

    void TextBox::setSelectionBgColor(Color val)
    {
        selectionBgColor = val;
        win->refresh();
    }

    void TextBox::setSelectionTextColor(Color val)
    {
        selectionTextColor = val;
        hasSelectionTextColor = true;
        win->refresh();
    }

    void TextBox::setPlaceholder(const std::wstring& val)
    {
        placeholder = val;
        buildLayout();
        win->refresh();
    }

    void TextBox::setPlaceholderColor(Color val)
    {
        placeholderColor = val;
        win->refresh();
    }

    void TextBox::setReadOnly(bool val)
    {
        if (readOnly == val) return;
        readOnly = val;
        if (readOnly) {
            caretVisible = false;
            if (focused) win->killTimer(timerId);
        }
        else if (focused) {
            caretVisible = true;
            win->setTimer(caretBlinkMs, timerId);
        }
        win->refresh();
    }

    void TextBox::setSingleLine(bool val)
    {
        if (singleLine == val) return;
        singleLine = val;
        if (singleLine) scrollY = 0.f;
        else scrollX = 0.f;
        buildLayout();
        resetCaretPos(caretIndex);
        win->refresh();
    }

    void TextBox::setScrollBarVisible(bool val)
    {
        if (scrollBarVisible == val) return;
        scrollBarVisible = val;
        if (!scrollBarVisible) {
            isHoverScrollBar = false;
            if (scrollBarDragging) {
                ReleaseCapture();
                scrollBarDragging = false;
            }
        }
        buildLayout();
        resetCaretPos(caretIndex);
        win->refresh();
    }

    void TextBox::setTextAlignCenter(bool val)
    {
        if (textAlignCenter == val) return;
        textAlignCenter = val;
        if (textAlignCenter) scrollX = 0.f;
        buildLayout();
        resetCaretPos(caretIndex);
        win->refresh();
    }

    void TextBox::setTextHoverCursor(bool val)
    {
        textHoverCursor = val;
    }

    void TextBox::setMouseSelectionEnabled(bool val)
    {
        mouseSelectionEnabled = val;
        if (!mouseSelectionEnabled && dragging) {
            ReleaseCapture();
            dragging = false;
        }
    }

    void TextBox::setMouseSelectOverTextOnly(bool val)
    {
        mouseSelectOverTextOnly = val;
    }

    void TextBox::setKeepFocusOnWindowBlur(bool val)
    {
        keepFocusOnWindowBlur = val;
    }

    void TextBox::setLineSpacing(float spacing)
    {
        if (lineSpacing == spacing) return;
        lineSpacing = spacing;
        buildLayout();
        resetCaretPos(caretIndex);
        setScrollY(scrollY);
        win->refresh();
    }

    void TextBox::setTextRangeColor(int start, int end, Color val)
    {
        if (end <= start) {
            if (rangeColorEnd <= rangeColorStart) return;
            rangeColorStart = 0;
            rangeColorEnd = 0;
            win->refresh();
            return;
        }
        if (rangeColorStart == start && rangeColorEnd == end && rangeColor == val) return;
        rangeColorStart = start;
        rangeColorEnd = end;
        rangeColor = val;
        win->refresh();
    }

    void TextBox::setSelectionRange(int start, int end)
    {
        const int len = static_cast<int>(text.length());
        const int nextAnchor = std::clamp(start, 0, len);
        const int nextCaret = std::clamp(end, 0, len);
        if (selAnchor == nextAnchor && caretIndex == nextCaret) return;
        selAnchor = nextAnchor;
        caretIndex = nextCaret;
        resetCaretPos(caretIndex);
        win->refresh();
    }

    void TextBox::holdFocusForHostPress()
    {
        holdFocusOnce = true;
    }

    void TextBox::fitHeightToText(float maxH, float minH)
    {
        if (!textLayout || wrapWidth() != lastLayoutW) {
            buildLayout();
        }
        if (!textLayout) return;
        const float d = win->dpi > 0.f ? win->dpi : 1.f;
        auto [pl, pt, pr, pb] = getPadding();
        float th = textH();
        if (th <= 0.f) {
            FLOAT cx{ 0.f }, cy{ 0.f };
            DWRITE_HIT_TEST_METRICS hm{};
            textLayout->HitTestTextPosition(0, FALSE, &cx, &cy, &hm);
            th = hm.height;
        }
        const float lo = (std::min)(minH, maxH);
        const float hi = (std::max)(minH, maxH);
        const float logicalH = std::clamp(std::ceil(th + (pt + pb) * d) / d, lo, hi);
        setHeight(logicalH);
        win->refresh();
    }

    void TextBox::setHeightAndReflow(float heightVal)
    {
        setHeight(heightVal);
        win->refresh();
    }

    void TextBox::selectAll()
    {
        selAnchor = 0;
        caretIndex = static_cast<int>(text.length());
        resetCaretPos(caretIndex);
        scrollCaretIntoView();
        win->refresh();
    }

    bool TextBox::isFocused() const
    {
        return focused;
    }

    // ---- 文本布局 -------------------------------------------------------------

    float TextBox::contentW() const
    {
        const float d = win->dpi;
        // getPadding 返回的是逻辑像素，w 是物理像素。
        auto [pl, pt, pr, pb] = const_cast<TextBox*>(this)->getPadding();
        return (std::max)(0.f, w - (pl + pr) * d);
    }

    float TextBox::contentH() const
    {
        const float d = win->dpi;
        auto [pl, pt, pr, pb] = const_cast<TextBox*>(this)->getPadding();
        return (std::max)(0.f, h - (pt + pb) * d);
    }

    float TextBox::textH() const
    {
        if (!textLayout) return 0.f;
        DWRITE_TEXT_METRICS m{};
        textLayout->GetMetrics(&m);
        return m.height;
    }

    bool TextBox::isEffectivelyVisible() const
    {
        for (const Node* n = this; n; n = n->parent) {
            if (!n->visual || !n->visual.IsVisible()) return false;
        }
        return true;
    }

    float TextBox::ancestorScrollY() const
    {
        float total{ 0.f };
        for (Node* p = parent; p; p = p->parent) {
            if (auto* sb = dynamic_cast<ScrollerBox*>(p)) {
                total += sb->getScrollY();
            }
        }
        return total;
    }

    void TextBox::createLayouts(float maxW)
    {
        auto d2d = D2D::get();
        if (!d2d || !d2d->dwriteFactory) return;
        const float px = fontSize * win->dpi;

        // 图标字体与系统字体不在同一个字体集合里，format 得按族名挑
        auto format = d2d->getTextFormat(fontFamily);
        if (!format) return;

        const DWRITE_TEXT_RANGE allRange{ 0, UINT32_MAX };
        const DWRITE_WORD_WRAPPING wrapMode = (singleLine || autoSize)
            ? DWRITE_WORD_WRAPPING_NO_WRAP
            : DWRITE_WORD_WRAPPING_EMERGENCY_BREAK;
        const DWRITE_TEXT_ALIGNMENT alignMode = (textAlignCenter && maxW < FLT_MAX)
            ? DWRITE_TEXT_ALIGNMENT_CENTER
            : DWRITE_TEXT_ALIGNMENT_LEADING;

        auto configureLayout = [&](IDWriteTextLayout* tl) {
            if (!tl) return;
            tl->SetFontSize(px, allRange);
            if (!fontFamily.empty()) tl->SetFontFamilyName(fontFamily.data(), allRange);
            tl->SetFontWeight(isBold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL, allRange);
            tl->SetFontStyle(isItalic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL, allRange);
            tl->SetWordWrapping(wrapMode);
            tl->SetTextAlignment(alignMode);
            if (lineSpacing > 0.f) {
                const float lsPx = lineSpacing * win->dpi;
                tl->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, lsPx, lsPx * 0.8f);
            }
        };

        d2d->dwriteFactory->CreateTextLayout(text.data(), static_cast<UINT32>(text.length()),
            format, maxW, FLT_MAX, textLayout.ReleaseAndGetAddressOf());
        configureLayout(textLayout.Get());

        if (!placeholder.empty()) {
            d2d->dwriteFactory->CreateTextLayout(placeholder.data(), static_cast<UINT32>(placeholder.length()),
                format, maxW, FLT_MAX, placeholderLayout.ReleaseAndGetAddressOf());
            configureLayout(placeholderLayout.Get());
        }
        else {
            placeholderLayout.Reset();
        }
    }

    float TextBox::wrapWidth() const
    {
        if (autoSize) return FLT_MAX;
        const float cw = contentW();
        return cw > 0.f ? cw : FLT_MAX;
    }

    float TextBox::vCenterOffset() const
    {
        if (!verticalCenter) return 0.f;
        const float over = textH() - contentH();
        return over < 0.f ? -over * 0.5f : 0.f;
    }

    void TextBox::applyAutoSize()
    {
        if (!textLayout) return;
        const float d = win->dpi;
        auto [pl, pt, pr, pb] = getPadding();
        DWRITE_TEXT_METRICS m{};
        textLayout->GetMetrics(&m);
        // 用 widthIncludingTrailingWhitespace：尾随空格也是用户打出来的，得占位置，
        // 不然在行尾按空格框不变宽，光标却已经跑到框外了。
        float tw = m.widthIncludingTrailingWhitespace;
        float th = m.height;
        // 空文本时 GetMetrics 给的宽高都是 0，拿行高兜底，否则框会塌成一条缝、光标无处可画。
        FLOAT cx{ 0.f }, cy{ 0.f };
        DWRITE_HIT_TEST_METRICS hm{};
        textLayout->HitTestTextPosition(0, FALSE, &cx, &cy, &hm);
        if (th <= 0.f) th = hm.height;
        // 至少留下光标那一竖线的宽度。
        tw = (std::max)(tw, caretW * d);
        // 连内边距一起往上取整到整像素再写回去：yoga 会把算出来的宽高吸附到整像素，
        // 这里给 42.7 这种小数，吸附成 42 就比文本本身还矮，凭空多出一根滚动条。
        // getPadding 是逻辑像素，setWidth/setHeight 也收逻辑像素（内部再乘 dpi）。
        setWidth(std::ceil(tw + (pl + pr) * d) / d);
        setHeight(std::ceil(th + (pt + pb) * d) / d);
    }

    void TextBox::buildLayout()
    {
        createLayouts(wrapWidth());
        if (autoSize) {
            // 不折行，内容永远装得下，不必考虑滚动条占宽。
            applyAutoSize();
        }
        // 第二趟：滚动条贴在右边框上，先占掉右内边距 —— 只有它比右内边距还宽时，
        // 才需要再挤占文本宽度，否则右侧文字会被压住。
        // 收窄只会让文本更高，所以不会和 needScrollBar 来回抖动。
        else if (contentW() > 0.f && needScrollBar()) {
            const float overlap = scrollBarW * win->dpi - getPaddingRight() * win->dpi;
            if (overlap > 0.f) createLayouts((std::max)(1.f, contentW() - overlap));
        }
        lastLayoutW = wrapWidth();
    }

    void TextBox::layout()
    {
        Node::layout();
        // 隐藏时（display:none）w/h 会变成 0，再往下走只会白重建一次 layout 又画一帧看不见的东西。
        if (!visual.IsVisible()) return;
        // 控件宽度变了（窗口 resize / flex 重排）要按新宽度重新折行。
        if (wrapWidth() != lastLayoutW) {
            buildLayout();
            resetCaretPos(caretIndex);
        }
        // 高度或宽度可能变化，滚动量要重新夹紧。
        setScrollY(scrollY);
        setScrollX(scrollX);
        paint();
    }

    void TextBox::onDpiChanged()
    {
        // 字号、内边距都是 dpi 派生量，重建 layout 即可；
        // applyDpiChange 之后 WinBase 会 relayout，paint 在 layout() 里发生。
        buildLayout();
        resetCaretPos(caretIndex);
    }

    // ---- 光标与选区 -----------------------------------------------------------

    void TextBox::resetCaretPos(int textIndex)
    {
        if (!textLayout) return;
        FLOAT cx{ 0.f }, cy{ 0.f };
        DWRITE_HIT_TEST_METRICS hm{};
        // 从文本位置推算坐标。isTrailingHit 传 FALSE，取字符的前导边。
        textLayout->HitTestTextPosition(static_cast<UINT32>(textIndex), FALSE, &cx, &cy, &hm);
        caretPos.x = cx;
        caretPos.y = cy;
        caretHeight = hm.height;
        caretVisible = focused && !readOnly;
    }

    int TextBox::hitTextIndex(POINT pos) const
    {
        if (!textLayout) return 0;
        const float d = win->dpi;
        auto [pl, pt, pr, pb] = const_cast<TextBox*>(this)->getPadding();
        const float scale = hitTestScale();
        const float invScale = scale > 0.f ? (1.f / scale) : 1.f;
        const float visY = y - ancestorScrollY();
        // 窗口坐标 -> 内容坐标：按 visual 缩放比反算，再减掉内边距并加回滚动量。
        const float lx = (static_cast<float>(pos.x) - x) * invScale - pl * d + scrollX;
        const float ly = (static_cast<float>(pos.y) - visY) * invScale - pt * d + scrollY - vCenterOffset();
        BOOL isTrailingHit{ FALSE }, isInside{ FALSE };
        DWRITE_HIT_TEST_METRICS hm{};
        textLayout->HitTestPoint(lx, ly, &isTrailingHit, &isInside, &hm);
        int index = static_cast<int>(hm.textPosition);
        // 点在字符后半边时落到它的后一个位置。
        if (isTrailingHit) index += static_cast<int>(hm.length);
        return std::clamp(index, 0, static_cast<int>(text.length()));
    }

    bool TextBox::isPosOverText(POINT pos) const
    {
        if (!textLayout || text.empty()) return false;
        if (!isEffectivelyVisible()) return false;
        if (!const_cast<TextBox*>(this)->isPosIn(pos)) return false;
        if (isPosInScrollBar(pos)) return false;
        const float d = win->dpi;
        auto [pl, pt, pr, pb] = const_cast<TextBox*>(this)->getPadding();
        const float scale = hitTestScale();
        const float invScale = scale > 0.f ? (1.f / scale) : 1.f;
        const float visY = y - ancestorScrollY();
        // 落在 padding 留白区内的坐标属于被裁剪掉的区域，不算压在字形上。
        const float px = static_cast<float>(pos.x);
        const float py = static_cast<float>(pos.y);
        if (px < x + pl * d * scale || px >= x + w - pr * d * scale ||
            py < visY + pt * d * scale || py >= visY + h - pb * d * scale) {
            return false;
        }
        const float lx = (px - x) * invScale - pl * d + scrollX;
        const float ly = (py - visY) * invScale - pt * d + scrollY - vCenterOffset();
        BOOL isTrailingHit{ FALSE }, isInside{ FALSE };
        DWRITE_HIT_TEST_METRICS hm{};
        if (FAILED(textLayout->HitTestPoint(lx, ly, &isTrailingHit, &isInside, &hm))) return false;
        return isInside == TRUE;
    }

    void TextBox::moveCaret(int index, bool extendSel)
    {
        caretIndex = std::clamp(index, 0, static_cast<int>(text.length()));
        if (!extendSel) selAnchor = caretIndex;
        resetCaretPos(caretIndex);
        scrollCaretIntoView();
        win->refresh();
    }

    int TextBox::selStart() const { return (std::min)(selAnchor, caretIndex); }
    int TextBox::selEnd()   const { return (std::max)(selAnchor, caretIndex); }
    bool TextBox::hasSelection() const { return selAnchor != caretIndex; }

    bool TextBox::delSelection()
    {
        if (!hasSelection()) return false;
        const int start = selStart();
        text.erase(static_cast<size_t>(start), static_cast<size_t>(selEnd() - start));
        caretIndex = start;
        selAnchor = start;
        buildLayout();
        resetCaretPos(caretIndex);
        scrollCaretIntoView();
        win->refresh();
        onTextChanged(this, text);
        return true;
    }

    void TextBox::insertText(const std::wstring& val)
    {
        if (val.empty()) return;
        // 有选区则先替换掉。delSelection 内部已经重建过 layout，这里插入后会再建一次，
        // 多一次重建换取逻辑清晰 —— 输入是低频操作，不值得为此把两件事揉在一起。
        delSelection();
        text.insert(static_cast<size_t>(caretIndex), val);
        caretIndex += static_cast<int>(val.length());
        selAnchor = caretIndex;
        buildLayout();
        resetCaretPos(caretIndex);
        scrollCaretIntoView();
        win->refresh();
        onTextChanged(this, text);
    }

    // ---- 滚动 -----------------------------------------------------------------

    float TextBox::maxScrollY() const
    {
        if (singleLine) return 0.f;
        const float over = textH() - contentH();
        // 不到半像素的溢出不算溢出：文本度量是小数、控件宽高被吸附到整像素，
        // 两边差个零点几是常态，那点差别根本看不见，却足以让滚动条冒出来。
        return over > scrollEps ? over : 0.f;
    }

    bool TextBox::canScroll() const
    {
        return maxScrollY() > 0.f;
    }

    float TextBox::maxScrollX() const
    {
        if (!singleLine || textAlignCenter || autoSize || !textLayout) return 0.f;
        DWRITE_TEXT_METRICS m{};
        textLayout->GetMetrics(&m);
        const float over = m.widthIncludingTrailingWhitespace + caretW * win->dpi - contentW();
        return over > scrollEps ? over : 0.f;
    }

    bool TextBox::needScrollBar() const
    {
        return scrollBarVisible && contentH() > 0.f && maxScrollY() > 0.f;
    }

    bool TextBox::isPosInScrollBar(POINT pos) const
    {
        if (!needScrollBar()) return false;
        const float d = win->dpi;
        const float visY = y - ancestorScrollY();
        // 滑轨紧贴控件右边框、纵向占满整个控件高度，四边都不留内边距。
        return pos.x >= x + w - scrollBarW * d && pos.x < x + w && pos.y >= visY && pos.y < visY + h;
    }

    bool TextBox::isPosInThumb(POINT pos) const
    {
        if (!isPosInScrollBar(pos)) return false;
        const float visY = y - ancestorScrollY();
        const float top = thumbY();
        return pos.y >= visY + top && pos.y < visY + top + thumbH();
    }

    float TextBox::thumbH() const
    {
        const float th = textH();
        if (th <= 0.f) return scrollThumbMinH * win->dpi;
        // 滑块长度 = 滑轨长度 × 可视比例（可视高 / 内容总高）。
        return std::round((std::max)(scrollThumbMinH * win->dpi, h * contentH() / th));
    }

    float TextBox::thumbY() const
    {
        const float maxScroll = maxScrollY();
        if (maxScroll <= 0.f) return 0.f;
        // 滑轨占满整个控件高度，所以没滚动时贴顶边、滚到底时贴底边。
        return std::round((h - thumbH()) * scrollY / maxScroll);
    }

    void TextBox::setScrollY(float val)
    {
        // snap 到整像素：带小数的偏移会让 ClearType 文本在滚动时发糊（同 ScrollerBox）。
        const float next = std::round(std::clamp(val, 0.f, maxScrollY()));
        if (next == scrollY) return;
        scrollY = next;
        win->refresh();
    }

    void TextBox::setScrollX(float val)
    {
        const float next = std::round(std::clamp(val, 0.f, maxScrollX()));
        if (next == scrollX) return;
        scrollX = next;
        win->refresh();
    }

    void TextBox::scrollCaretIntoView()
    {
        const float visH = contentH();
        if (visH > 0.f) {
            if (caretPos.y < scrollY) {
                setScrollY(caretPos.y);
            }
            else if (caretPos.y + caretHeight > scrollY + visH) {
                setScrollY(caretPos.y + caretHeight - visH);
            }
        }
        if (singleLine && !textAlignCenter) {
            const float visW = contentW();
            if (visW > 0.f) {
                const float cwCaret = caretW * win->dpi;
                if (caretPos.x < scrollX) {
                    setScrollX(caretPos.x);
                }
                else if (caretPos.x + cwCaret > scrollX + visW) {
                    setScrollX(caretPos.x + cwCaret - visW);
                }
            }
        }
    }

    // ---- 焦点 -----------------------------------------------------------------

    void TextBox::focus()
    {
        if (focused) return;
        focused = true;
        caretVisible = !readOnly;
        // 键盘消息发给宿主窗口，先确保它自己有焦点。
        SetFocus(win->hwnd);
        if (!readOnly) win->setTimer(caretBlinkMs, timerId);
        win->refresh();
        onFocusChanged(this, true);
    }

    void TextBox::blur()
    {
        if (!focused) return;
        focused = false;
        caretVisible = false;
        // 失焦时清掉选区：留着高亮会让人以为还能编辑。
        selAnchor = caretIndex;
        win->killTimer(timerId);
        win->refresh();
        onFocusChanged(this, false);
    }

    // ---- 绘制 -----------------------------------------------------------------

    void TextBox::paint()
    {
        if (!canvas) return;
        auto ctx = canvas->startPaint();
        if (!ctx) return;
        // swap chain 的后台缓冲里是上一轮的旧内容，必须自己清屏。
        // 背景由 Node 的 setBg 画在父 visual 上，这里保持透明。
        ctx->Clear(0);

        const float d = win->dpi;
        auto [pl, pt, pr, pb] = getPadding();
        // canvas 是绝对定位、靠负 inset 撑满整个边框盒的，所以它的原点就是控件原点，
        // 尺寸就是 w × h —— 文本要自己偏移 padding，滚动条则能一直贴到右边框。
        const float ox = pl * d;
        const float oy = pt * d;
        const float cw = contentW();
        const float ch = contentH();
        const float vcOff = vCenterOffset();

        ComPtr<ID2D1SolidColorBrush> brush;
        ctx->CreateSolidColorBrush(color.getD2DColor(), brush.GetAddressOf());

        // 裁剪到内容区，滚动时溢出的文本不会画到内边距上。
        ctx->PushAxisAlignedClip(D2D1::RectF(ox, oy, ox + cw, oy + ch), D2D1_ANTIALIAS_MODE_ALIASED);

        if (text.empty() && placeholderLayout && (!focused || readOnly)) {
            ComPtr<ID2D1SolidColorBrush> phBrush;
            ctx->CreateSolidColorBrush(placeholderColor.getD2DColor(), phBrush.GetAddressOf());
            ctx->DrawTextLayout({ ox, oy + vcOff }, placeholderLayout.Get(), phBrush.Get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
        }
        else if (textLayout) {
            // 只要有选区就绘制选区高亮（即使未聚焦，供外部如 OCR 浮层通过 setSelectionRange 渲染选区）。
            if (hasSelection()) {
                ComPtr<ID2D1SolidColorBrush> selBrush;
                ctx->CreateSolidColorBrush(selectionBgColor.getD2DColor(), selBrush.GetAddressOf());
                // 选区底色画在文字底下，所以先画。坐标系整体平移到文本原点，
                // 这样 HitTestTextRange 返回的布局坐标可以直接用。
                ctx->SetTransform(D2D1::Matrix3x2F::Translation(ox - scrollX, oy + vcOff - scrollY));
                paintSelectionBg(ctx, selBrush.Get());
                ctx->SetTransform(D2D1::Matrix3x2F::Identity());
            }

            ComPtr<ID2D1SolidColorBrush> rangeBrush;
            ComPtr<ID2D1SolidColorBrush> selTextBrush;
            const int textLen = static_cast<int>(text.length());
            const DWRITE_TEXT_RANGE allRange{ 0, UINT32_MAX };
            textLayout->SetDrawingEffect(nullptr, allRange);

            if (rangeColorEnd > rangeColorStart && textLen > 0) {
                const int rs = std::clamp(rangeColorStart, 0, textLen);
                const int re = std::clamp(rangeColorEnd, 0, textLen);
                if (re > rs) {
                    ctx->CreateSolidColorBrush(rangeColor.getD2DColor(), rangeBrush.GetAddressOf());
                    if (rangeBrush) {
                        textLayout->SetDrawingEffect(rangeBrush.Get(),
                            DWRITE_TEXT_RANGE{ static_cast<UINT32>(rs), static_cast<UINT32>(re - rs) });
                    }
                }
            }
            if (hasSelection() && hasSelectionTextColor && textLen > 0) {
                const int ss = std::clamp(selStart(), 0, textLen);
                const int se = std::clamp(selEnd(), 0, textLen);
                if (se > ss) {
                    ctx->CreateSolidColorBrush(selectionTextColor.getD2DColor(), selTextBrush.GetAddressOf());
                    if (selTextBrush) {
                        textLayout->SetDrawingEffect(selTextBrush.Get(),
                            DWRITE_TEXT_RANGE{ static_cast<UINT32>(ss), static_cast<UINT32>(se - ss) });
                    }
                }
            }

            ctx->DrawTextLayout({ ox - scrollX, oy + vcOff - scrollY }, textLayout.Get(), brush.Get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
            // 绘制完毕立刻清掉临时画刷引用，避免与当前 ctx 生命周期耦合。
            textLayout->SetDrawingEffect(nullptr, allRange);

            if (focused && !readOnly && caretVisible) {
                ComPtr<ID2D1SolidColorBrush> caretBrush;
                ctx->CreateSolidColorBrush(caretColor.getD2DColor(), caretBrush.GetAddressOf());
                // DrawLine 是以线宽中心对齐的，光标在行首时左半边会压到裁剪边界上，
                // 所以最少让它往右挪半个线宽。
                const float lw = caretW * d;
                const float cx = ox + (std::max)(caretPos.x - scrollX, lw * 0.5f);
                const float cy = oy + vcOff + caretPos.y - scrollY;
                ctx->DrawLine({ cx, cy }, { cx, cy + caretHeight }, caretBrush.Get(), lw);
            }
        }

        ctx->PopAxisAlignedClip();

        // 滚动条：只在内容溢出且滚动条可见时画。四边都不留内边距 —— 横向紧贴右边框，
        // 滑轨纵向占满整个控件高度，所以没滚动时滑块贴顶边、滚到底时贴底边。
        if (needScrollBar()) {
            const float barW = scrollBarW * d;
            const float left = w - barW;
            ComPtr<ID2D1SolidColorBrush> sbBrush;
            ctx->CreateSolidColorBrush(Color(0x88888833).getD2DColor(), sbBrush.GetAddressOf());
            // 悬停（含拖拽中）时才把滑轨底色画出来，比滑块浅一档。
            if (isHoverScrollBar) {
                ctx->FillRectangle(D2D1::RectF(left, 0.f, w, h), sbBrush.Get());
            }
            sbBrush->SetColor(Color(isHoverScrollBar ? 0x88888888 : 0x88888866).getD2DColor());
            const float top = thumbY();
            auto rc = D2D1::RoundedRect(D2D1::RectF(left, top, w, top + thumbH()),
                barW * 0.5f, barW * 0.5f);
            ctx->FillRoundedRectangle(rc, sbBrush.Get());
        }

        canvas->finishPaint();
    }

    void TextBox::paintSelectionBg(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush)
    {
        if (!textLayout) return;
        const int start = selStart();
        const int end = selEnd();
        if (end <= start) return;
        // HitTestTextRange 直接给出选区覆盖的所有矩形（自动按行、按双向文本切分），
        // 比自己遍历 GetLineMetrics 逐行推算可靠得多。先问需要多大的数组。
        UINT32 count{ 0 };
        textLayout->HitTestTextRange(static_cast<UINT32>(start), static_cast<UINT32>(end - start),
            0.f, 0.f, nullptr, 0, &count);
        if (count == 0) return;
        std::vector<DWRITE_HIT_TEST_METRICS> metrics(count);
        if (FAILED(textLayout->HitTestTextRange(static_cast<UINT32>(start), static_cast<UINT32>(end - start),
            0.f, 0.f, metrics.data(), count, &count))) return;
        for (const auto& m : metrics) {
            ctx->FillRectangle(D2D1::RectF(m.left, m.top, m.left + m.width, m.top + m.height), brush);
        }
    }

    // ---- 事件 -----------------------------------------------------------------

    void TextBox::onDown(POINT pos, bool isRight)
    {
        if (isRight) return;
        const bool hold = holdFocusOnce;
        holdFocusOnce = false;
        if (!isEffectivelyVisible()) return;
        if (!isPosIn(pos)) {
            // 点在控件外：失焦（被 holdFocusForHostPress 保护时跳过这一次）。
            if (mouseSelectionEnabled && !hold) blur();
            return;
        }
        if (isPosInScrollBar(pos)) {
            // 点滚动条不动光标、也不改焦点态 —— 它不是文本区。
            SetCapture(win->hwnd);
            scrollBarDragging = true;
            isHoverScrollBar = true;
            const float th = thumbH();
            const float trackFree = h - th;
            const float visY = y - ancestorScrollY();
            if (!isPosInThumb(pos) && trackFree > 0.f) {
                // 点在滑轨空白处：先把滑块中心挪到点击点，之后可以接着往下拖。
                setScrollY((static_cast<float>(pos.y) - visY - th * 0.5f) / trackFree * maxScrollY());
            }
            dragStartMouseY = static_cast<float>(pos.y);
            dragStartScrollY = scrollY;
            win->refresh();
            return;
        }
        if (!mouseSelectionEnabled) return;
        if (mouseSelectOverTextOnly && !isPosOverText(pos)) {
            if (!hold) blur();
            return;
        }
        focus();
        // 捕获鼠标：拖选过程中光标移出控件甚至移出窗口，仍能收到 WM_MOUSEMOVE。
        SetCapture(win->hwnd);
        dragging = true;
        moveCaret(hitTextIndex(pos), (GetKeyState(VK_SHIFT) & 0x8000) != 0);
    }

    void TextBox::onMove(POINT pos)
    {
        if (!isEffectivelyVisible()) {
            if (scrollBarDragging) {
                ReleaseCapture();
                scrollBarDragging = false;
            }
            if (dragging) {
                ReleaseCapture();
                dragging = false;
            }
            if (isHover) {
                isHover = false;
                isHoverOverText = false;
                isHoverScrollBar = false;
                onLeave(this);
            }
            return;
        }
        if (scrollBarDragging) {
            // 鼠标走过的距离按"滑轨可用行程 : 内容可滚距离"换算成滚动量。
            const float trackFree = h - thumbH();
            if (trackFree > 0.f) {
                setScrollY(dragStartScrollY + (static_cast<float>(pos.y) - dragStartMouseY) / trackFree * maxScrollY());
            }
            return;
        }
        if (dragging) {
            // 拖动中：锚点不动，只移光标 —— 于是选区随鼠标伸缩。
            moveCaret(hitTextIndex(pos), true);
            return;
        }
        // mouseLeave 会广播 {INT_MAX, INT_MAX}，isPosIn 自然返回 false，hover 正确复位。
        const bool nextHover = isPosIn(pos);
        const bool hoverChanged = (nextHover != isHover);
        isHover = nextHover;
        isHoverOverText = isHover && isPosOverText(pos);
        const bool onBar = isHover && isPosInScrollBar(pos);
        if (onBar != isHoverScrollBar) {
            isHoverScrollBar = onBar;
            win->refresh();
        }
        if (hoverChanged) {
            if (isHover) onEnter(this);
            else onLeave(this);
        }
    }

    void TextBox::onUp(POINT pos, bool isRight)
    {
        (void)isRight;
        if (scrollBarDragging) {
            ReleaseCapture();
            scrollBarDragging = false;
            // 松手时鼠标可能已经不在滚动条上了，hover 态要按当前位置重算。
            const bool nextHover = isEffectivelyVisible() && isPosIn(pos);
            const bool hoverChanged = (nextHover != isHover);
            isHover = nextHover;
            isHoverOverText = isHover && isPosOverText(pos);
            isHoverScrollBar = isHover && isPosInScrollBar(pos);
            win->refresh();
            if (hoverChanged) {
                if (isHover) onEnter(this);
                else onLeave(this);
            }
            return;
        }
        if (!dragging) return;
        ReleaseCapture();
        dragging = false;
        caretVisible = !readOnly;
        const bool nextHover = isEffectivelyVisible() && isPosIn(pos);
        const bool hoverChanged = (nextHover != isHover);
        isHover = nextHover;
        isHoverOverText = isHover && isPosOverText(pos);
        isHoverScrollBar = isHover && isPosInScrollBar(pos);
        win->refresh();
        if (hoverChanged) {
            if (isHover) onEnter(this);
            else onLeave(this);
        }
    }

    void TextBox::onWheel(POINT pos, float space)
    {
        if (!isEffectivelyVisible()) return;
        if (!isPosIn(pos)) return;
        if (maxScrollY() <= 0.f) return;
        // space 是像素量，上滚为正 -> 内容向下走 -> scrollY 减小。
        setScrollY(scrollY - space);
    }

    void TextBox::onCharInput(UINT code)
    {
        if (!focused || readOnly) return;
        // 控制字符与退格交给 onKey 处理（Tab 也在那边统一转成空格）。
        if (code < 0x20 || code == 0x7F) return;
        wchar_t chars[2]{ static_cast<wchar_t>(code), 0 };
        int len = 1;
        if (code > 0xFFFF) {
            // 拆代理对，From http://unicode.org/faq/utf_bom.html#35
            chars[0] = static_cast<wchar_t>(0xD800 + (code >> 10) - (0x10000 >> 10));
            chars[1] = static_cast<wchar_t>(0xDC00 + (code & 0x3FF));
            len = 2;
        }
        insertText(std::wstring(chars, static_cast<size_t>(len)));
    }

    void TextBox::onKey(UINT key)
    {
        if (!focused) return;
        const bool isCtrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool isShift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        const int len = static_cast<int>(text.length());

        if (isCtrl) {
            if (key == 'A') {
                selectAll();
            }
            else if (key == 'C') {
                if (!hasSelection()) return;
                Util::setTextToClipboard(text.substr(static_cast<size_t>(selStart()),
                    static_cast<size_t>(selEnd() - selStart())));
            }
            else if (key == 'X') {
                if (readOnly || !hasSelection()) return;
                Util::setTextToClipboard(text.substr(static_cast<size_t>(selStart()),
                    static_cast<size_t>(selEnd() - selStart())));
                delSelection();
            }
            else if (key == 'V') {
                if (readOnly) return;
                auto str = Util::getTextFromClipboard();
                // 剪贴板里的 \r\n 归一成 \n（单行模式下直接去除 \r/\n）。
                std::wstring normalized;
                normalized.reserve(str.size());
                for (size_t i = 0; i < str.size(); ++i) {
                    if (singleLine) {
                        if (str[i] == L'\r' || str[i] == L'\n') continue;
                        normalized.push_back(str[i]);
                    }
                    else if (str[i] == L'\r') {
                        if (i + 1 < str.size() && str[i + 1] == L'\n') continue;
                        normalized.push_back(L'\n');
                    }
                    else {
                        normalized.push_back(str[i]);
                    }
                }
                insertText(normalized);
            }
            return;
        }

        if (key == VK_RETURN) {
            if (readOnly) return;
            if (singleLine) {
                blur();
                return;
            }
            insertText(L"\n");
        }
        else if (key == VK_TAB) {
            if (readOnly) return;
            insertText(std::wstring(static_cast<size_t>(tabSpaces), L' '));
        }
        else if (key == VK_BACK) {
            if (readOnly) return;
            if (delSelection()) return;
            if (caretIndex == 0) return;
            // \r\n 当一个字符删。
            int step = 1;
            if (caretIndex >= 2 && text[caretIndex - 1] == L'\n' && text[caretIndex - 2] == L'\r') step = 2;
            text.erase(static_cast<size_t>(caretIndex - step), static_cast<size_t>(step));
            caretIndex -= step;
            selAnchor = caretIndex;
            buildLayout();
            resetCaretPos(caretIndex);
            scrollCaretIntoView();
            win->refresh();
            onTextChanged(this, text);
        }
        else if (key == VK_DELETE) {
            if (readOnly) return;
            if (delSelection()) return;
            if (caretIndex >= len) return;
            int step = 1;
            if (caretIndex + 1 < len && text[caretIndex] == L'\r' && text[caretIndex + 1] == L'\n') step = 2;
            text.erase(static_cast<size_t>(caretIndex), static_cast<size_t>(step));
            buildLayout();
            resetCaretPos(caretIndex);
            scrollCaretIntoView();
            win->refresh();
            onTextChanged(this, text);
        }
        else if (key == VK_LEFT) {
            // 无 shift 且有选区时，左键收缩到选区左端而不是单步左移 —— 标准编辑器行为。
            if (!isShift && hasSelection()) moveCaret(selStart(), false);
            else moveCaret(caretIndex - 1, isShift);
        }
        else if (key == VK_RIGHT) {
            if (!isShift && hasSelection()) moveCaret(selEnd(), false);
            else moveCaret(caretIndex + 1, isShift);
        }
        else if (key == VK_UP || key == VK_DOWN) {
            if (!textLayout) return;
            // 用当前光标的 x 去命中上/下一行的 y。这样连续上下移动能保持横向位置。
            const float targetY = key == VK_UP ? caretPos.y - caretHeight * 0.5f
                                               : caretPos.y + caretHeight * 1.5f;
            BOOL isTrailingHit{ FALSE }, isInside{ FALSE };
            DWRITE_HIT_TEST_METRICS hm{};
            textLayout->HitTestPoint(caretPos.x, targetY, &isTrailingHit, &isInside, &hm);
            int index = static_cast<int>(hm.textPosition);
            if (isTrailingHit) index += static_cast<int>(hm.length);
            moveCaret(index, isShift);
        }
        else if (key == VK_HOME) {
            if (!textLayout) return;
            BOOL isTrailingHit{ FALSE }, isInside{ FALSE };
            DWRITE_HIT_TEST_METRICS hm{};
            textLayout->HitTestPoint(0.f, caretPos.y, &isTrailingHit, &isInside, &hm);
            moveCaret(static_cast<int>(hm.textPosition), isShift);
        }
        else if (key == VK_END) {
            if (!textLayout) return;
            BOOL isTrailingHit{ FALSE }, isInside{ FALSE };
            DWRITE_HIT_TEST_METRICS hm{};
            // 用一个必然超出行宽的 x 命中行尾。
            textLayout->HitTestPoint(FLT_MAX, caretPos.y, &isTrailingHit, &isInside, &hm);
            int index = static_cast<int>(hm.textPosition);
            if (isTrailingHit) index += static_cast<int>(hm.length);
            moveCaret(index, isShift);
        }
        else if (key == VK_ESCAPE) {
            blur();
        }
    }

    void TextBox::onImeStart()
    {
        if (!focused || readOnly) return;
        HIMC himc = ImmGetContext(win->hwnd);
        if (!himc) return;
        const float d = win->dpi;
        auto [pl, pt, pr, pb] = getPadding();
        const float visY = y - ancestorScrollY();
        // 组字窗口 / 候选框的位置是相对宿主窗口客户区的，所以要把光标的内容坐标
        // 换算回窗口坐标：内容原点 = 控件原点 + padding，再减掉滚动量。
        const float cx = (std::min)(x + pl * d + caretPos.x - scrollX, win->w - 1.f);
        const float cyTop = visY + pt * d + caretPos.y - scrollY + vCenterOffset();
        const float cyBottom = (std::min)(cyTop + caretHeight, win->h - 1.f);

        // 组字窗口贴着光标顶端 —— 组字中的文字应该出现在正在编辑的那一行上。
        COMPOSITIONFORM comp{};
        comp.dwStyle = CFS_FORCE_POSITION;
        comp.ptCurrentPos = { static_cast<LONG>(cx), static_cast<LONG>(cyTop) };
        ImmSetCompositionWindow(himc, &comp);

        // 候选框用 CFS_EXCLUDE 而不是 CFS_CANDIDATEPOS：后者是让候选框左上角对齐
        // ptCurrentPos，于是候选框会压在正在输入的那一行上（看着就是偏上偏左）。
        // CFS_EXCLUDE 把光标所在的整个矩形交给输入法当排除区，它会把候选框摆到下方。
        CANDIDATEFORM cand{};
        cand.dwStyle = CFS_EXCLUDE;
        cand.ptCurrentPos = { static_cast<LONG>(cx), static_cast<LONG>(cyBottom) };
        cand.rcArea = {
            static_cast<LONG>(cx),
            static_cast<LONG>(cyTop),
            static_cast<LONG>(cx + caretW * d),
            static_cast<LONG>(cyBottom)
        };
        ImmSetCandidateWindow(himc, &cand);
        ImmReleaseContext(win->hwnd, himc);
    }

    void TextBox::onCursorEvent(bool* handled)
    {
        // onCursor 不带坐标，所以 hover 态必须在 onMove 里自己缓存。
        // 拖滑块时鼠标可能已经移出控件，这时也得继续按滚动条来（别闪回 I 形光标）。
        if (!isEffectivelyVisible()) return;
        if (!isHover && !scrollBarDragging) return;
        // 滚动条不是文本区，要用箭头而不是 I 形光标。
        if (isHoverScrollBar || scrollBarDragging) {
            SetCursor(LoadCursor(nullptr, IDC_ARROW));
            *handled = true;
            return;
        }
        if (!textHoverCursor) return;
        if (mouseSelectOverTextOnly && !isHoverOverText) return;
        SetCursor(LoadCursor(nullptr, IDC_IBEAM));
        *handled = true;
    }

    void TextBox::onTick(UINT id)
    {
        if (id != timerId || !focused || readOnly) return;
        // 拖选过程中让光标保持常亮，闪烁会干扰视觉。
        if (dragging) return;
        caretVisible = !caretVisible;
        win->refresh();
    }
}
