#pragma once
#include <string>
#include <wrl.h>
#include <d2d1_1.h>
#include <dwrite_3.h>
#include "Node.h"
#include "Color.h"

namespace Ling {
    class WinBase;
    class Canvas;

    // 多行文本输入控件。
    //
    // 布局：尺寸由外部 flex / setWidth/setHeight 决定，高度固定不随内容增长；
    //       内容超出可视高度时可滚轮滚动，光标移动时自动滚入可视区。
    //       文本按内容区宽度自动换行（DWrite 负责折行），所以没有横向滚动。
    //
    // 外观：背景 / 边框 / 圆角直接用 Node 现成的 setBg / setBorder / setBorderRadius；
    //       内边距用 Node::setPadding，文本区域即 padding 以内的部分。
    //
    // 焦点：控件自己维护焦点态 —— 点在自己身上聚焦，点在别处或宿主窗口失焦时失焦。
    //       只有聚焦时才画光标、才响应键盘。同一窗口内可以放多个 TextBox。
    class TextBox : public Node
    {
    public:
        TextBox(WinBase* win);
        ~TextBox();

        void setText(const std::wstring& val);
        std::wstring getText();
        void setFontSize(float val);
        void setFontFamily(const std::wstring& val);
        void setBold(bool val);
        void setItalic(bool val);
        // 自适应尺寸：文本不折行，控件宽高跟着文本内容长。
        // 开启后 setWidth/setHeight 设的尺寸会被覆盖，也不会再出现滚动条（内容永远装得下）。
        void setAutoSize(bool val);
        // 垂直居中：文本总高度小于内容区时，绘制位置下移使其视觉上居中。
        // 文本溢出时此设置无效（正常滚动）。
        void setVerticalCenter(bool val);
        // 文字颜色。未单独设置光标色时，光标也用这个颜色。
        void setColor(Color color);
        void setCaretColor(Color color);
        void setSelectionBgColor(Color color);
        // 选中文本的前景色（未设置时沿用文字本色）。
        void setSelectionTextColor(Color color);
        // 占位符：仅在文本为空时显示，不参与编辑。
        void setPlaceholder(const std::wstring& val);
        void setPlaceholderColor(Color color);

        // 只读模式：禁止输入/粘贴/剪切/退格/删除/回车与光标显示，仍允许选区与 Ctrl+C 复制。
        void setReadOnly(bool val);
        // 单行模式：不自动折行、不显示纵向滚动条，粘贴去除 \r/\n，回车失焦。
        void setSingleLine(bool val);
        // 滚动条显隐：隐藏时不再绘制与命中滚动条、也不为滚动条收窄排版宽度，但滚轮滚动照常可用。
        void setScrollBarVisible(bool val);
        // 水平居中对齐（对正文与占位符同时生效）。
        void setTextAlignCenter(bool val);
        // 控制停悬时是否覆盖光标为 IDC_IBEAM。
        void setTextHoverCursor(bool val);
        // 禁用鼠标点击聚焦与拖选（用于外部统一管理选区，如 OCR 浮层）。
        void setMouseSelectionEnabled(bool val);
        // 仅当点击落在真实字形上时才聚焦/拖选（空白区留给宿主拖拽窗口）。
        void setMouseSelectOverTextOnly(bool val);
        // 宿主窗口失焦时保持控件焦点（用于 NOACTIVATE 属性气泡中的输入框）。
        void setKeepFocusOnWindowBlur(bool val);
        // 固定行高（逻辑像素，<= 0 表示恢复默认行高）。
        void setLineSpacing(float spacing);
        // 指定字符区间 [start, end) 的前景色；end <= start 时清除。
        void setTextRangeColor(int start, int end, Color color);
        // 以编程方式设置选区 [start, end)（未聚焦时也会渲染选区高亮）。
        void setSelectionRange(int start, int end);
        // 一次性保护：阻止紧接着的外部点击把当前输入框失焦。
        void holdFocusForHostPress();
        // 按折行后的文本高度自适应调整控件高度（逻辑像素，夹在 [minH, maxH]）并刷新重排。
        void fitHeightToText(float maxH, float minH);
        // 设置逻辑高度并触发刷新重排。
        void setHeightAndReflow(float h);

        // 鼠标坐标（窗口坐标系）-> 文本位置。
        int hitTextIndex(POINT pos) const;
        // 鼠标（窗口坐标）是否落在滚动条那一竖条上。
        bool isPosInScrollBar(POINT pos) const;
        // 鼠标（窗口坐标）是否落在真实字形上。
        bool isPosOverText(POINT pos) const;
        // 内容是否超出可视高度、允许滚轮滚动。
        bool canScroll() const;

        void selectAll();
        bool isFocused() const;
        // 主动聚焦 / 结束编辑。控件自己也会在点击、ESC、宿主窗口失焦时调它们。
        void focus();
        void blur();
    public:
        // 文本被编辑后触发（setText 也会触发）。
        winrt::event<winrt::delegate<TextBox*, const std::wstring&>> onTextChanged;
        // 焦点态变化后触发。宿主可以据此接管"编辑开始 / 结束"这件事，
        // 不必自己去判断点击落在哪、按的是不是 ESC。
        winrt::event<winrt::delegate<TextBox*, bool>> onFocusChanged;
        // 鼠标进入 / 离开控件时触发。
        winrt::event<winrt::delegate<TextBox*>> onEnter;
        winrt::event<winrt::delegate<TextBox*>> onLeave;
    protected:
        void layout() override;
        void onDpiChanged() override;
        // 子类若在 layout() 中对 visual 做了缩放并回写几何，可覆写此比例供命中测试反算布局坐标。
        virtual float hitTestScale() const { return 1.f; }
    private:
        // 内容与滚动都由自身绘制，屏蔽掉子节点与内部布局相关的 API（同 Text / Slider 的做法）。
        // setWidth/setHeight/setPadding/setBg/setBorder* 保持可用。
        using Node::makeChild;
        using Node::setFlexWrap;
        using Node::setAlignItems;
        using Node::setJustifyContent;
        using Node::setFlexDirection;

        // ---- 文本布局 ----
        // 按当前内容区宽度重建 textLayout。文字、字号、字体、控件宽度变化后都要调。
        void buildLayout();
        // 按指定折行宽度创建 textLayout / placeholderLayout。只由 buildLayout 调用。
        void createLayouts(float maxW);
        // 折行宽度：autoSize 时不折行，否则按内容区宽度。布局还没跑过（宽度为 0）时也不折行，
        // 等 layout() 拿到真实宽度再重建。判断"要不要重建 layout"用它而不是 contentW ——
        // autoSize 下 w 是由文本反推出来的，拿 contentW 比会每帧都判定成"宽度变了"。
        float wrapWidth() const;
        // 垂直居中偏移量（物理像素）。verticalCenter 开启且文本未溢出时返回居中偏移，否则 0。
        float vCenterOffset() const;
        // autoSize 下按文本度量反推控件宽高并写回 yoga。只由 buildLayout 调用。
        void applyAutoSize();
        // 内容区（padding 以内）的宽高，物理像素。也就是 canvas 的宽高。
        float contentW() const;
        float contentH() const;
        // textLayout 的总高度，物理像素。
        float textH() const;
        // 自身及全部祖先 visual 是否都可见。
        bool isEffectivelyVisible() const;
        // 祖先 ScrollerBox 累加的纵向滚动偏移（物理像素）。
        float ancestorScrollY() const;

        // ---- 光标与选区 ----
        // 文本位置 -> 光标坐标（内容坐标系，未减 scrollY）。
        void resetCaretPos(int textIndex);
        // 把光标移到 index。extendSel 为真则保持锚点扩选，否则清掉选区并把锚点跟到光标。
        void moveCaret(int index, bool extendSel);
        int selStart() const;
        int selEnd() const;
        bool hasSelection() const;
        // 删掉选中文本。没有选区时返回 false，调用方据此决定是否执行单字符删除。
        bool delSelection();
        void insertText(const std::wstring& val);

        // ---- 滚动 ----
        float maxScrollY() const;
        void setScrollY(float val);
        float maxScrollX() const;
        void setScrollX(float val);
        void scrollCaretIntoView();
        // 内容高度超出可视高度且滚动条可见 —— 需要显示滚动条。
        bool needScrollBar() const;
        // 鼠标（窗口坐标）是否落在滑块上（而不是滑轨的空白处）。
        bool isPosInThumb(POINT pos) const;
        // 滑块的高度与顶端位置（canvas 坐标，也就是相对控件原点）。
        float thumbH() const;
        float thumbY() const;

        // ---- 绘制 ----
        void paint();
        void paintSelectionBg(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush);

        // ---- 事件 ----
        void onDown(POINT pos, bool isRight);
        void onMove(POINT pos);
        void onUp(POINT pos, bool isRight);
        void onWheel(POINT pos, float space);
        void onKey(UINT key);
        void onCharInput(UINT code);
        void onImeStart();
        void onCursorEvent(bool* handled);
        void onTick(UINT id);
    private:
        // 文本画在这块画布上。用 swap chain 后端：光标每 500ms 闪一次，属于"每帧重画"，
        // 单缓冲 surface 会被合成器采样到"擦干净→重画"的中间态而闪烁。
        Canvas* canvas{ nullptr };
        Microsoft::WRL::ComPtr<IDWriteTextLayout> textLayout;
        Microsoft::WRL::ComPtr<IDWriteTextLayout> placeholderLayout;
        std::wstring text;
        std::wstring placeholder;
        std::wstring fontFamily;
        float fontSize{ 14.f };
        float lineSpacing{ 0.f };
        bool isBold{ false }, isItalic{ false };
        // 尺寸跟着文本走（不折行）。见 setAutoSize。
        bool autoSize{ false };
        bool verticalCenter{ false };
        bool readOnly{ false };
        bool singleLine{ false };
        bool scrollBarVisible{ true };
        bool textAlignCenter{ false };
        bool textHoverCursor{ true };
        bool mouseSelectionEnabled{ true };
        bool mouseSelectOverTextOnly{ false };
        bool keepFocusOnWindowBlur{ false };
        bool holdFocusOnce{ false };

        Color color{ 0x333333FF };
        Color caretColor{ 0x333333FF };
        Color selectionBgColor{ 0x99C9EF99 };
        Color selectionTextColor{ 0x333333FF };
        Color placeholderColor{ 0xAAAAAAFF };
        bool hasCaretColor{ false };
        bool hasSelectionTextColor{ false };

        int rangeColorStart{ 0 };
        int rangeColorEnd{ 0 };
        Color rangeColor{ 0 };

        // 光标在文本中的位置，以及选区锚点。选区恒为 [min(anchor,caret), max(anchor,caret)]。
        int caretIndex{ 0 };
        int selAnchor{ 0 };
        // 光标坐标（内容坐标系）与高度。
        D2D1_POINT_2F caretPos{ 0.f, 0.f };
        float caretHeight{ 0.f };
        bool caretVisible{ false };

        float scrollY{ 0.f };
        float scrollX{ 0.f };
        // 重建 layout 的判断依据：内容区宽度没变就不必重建。
        float lastLayoutW{ -1.f };

        bool focused{ false }, isHover{ false }, isHoverOverText{ false }, dragging{ false };
        // 鼠标是否悬在滚动条上：onCursor 事件不带坐标，只能在 onMouseMove 里缓存。
        bool isHoverScrollBar{ false };
        // 正在拖拽滑块。拖拽起点的鼠标 y 与当时的 scrollY —— 增量式换算，
        // 免得用"鼠标当前位置直接映射"导致按住滑块中段时滑块瞬间跳到鼠标下。
        bool scrollBarDragging{ false };
        float dragStartMouseY{ 0.f }, dragStartScrollY{ 0.f };
        // 光标闪烁定时器 id。同窗口内多个 TextBox 必须用不同 id，否则失焦那个的
        // killTimer 会顺手把刚聚焦那个的定时器杀掉，光标就不闪了。
        UINT timerId{ 0 };
        winrt::event_token downTok{}, moveTok{}, upTok{}, wheelTok{},
            keyTok{}, charTok{}, imeTok{}, blurTok{}, cursorTok{}, tickTok{};
    };
}
