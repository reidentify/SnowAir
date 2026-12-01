#pragma once
#include <string>
#include <winrt/base.h>
#include "Node.h"
#include "Color.h"

namespace Ling {
    class WinBase;
    class Text;   // 实现在 include/Text.h，Label 只持有指针，头文件无需可见

    // 复合组件：外层是一个标准 flex 容器（支持 flexGrow/setBg/对齐 等所有 Node 特性），
    // 内层是一个私有的 Text 节点，负责实际的文本绘制。
    // surface 尺寸只随文字 metric 走，与容器尺寸无关。
    class Label : public Node
    {
    public:
        Label(WinBase* win);
        ~Label();
        std::wstring getText();
        void setText(const std::wstring& text);
        void setFontSize(float val);
        void setFontFamily(const std::wstring& val);
        void setFontWeight(int weight);
        void setColor(Color color);
        void setTextRangeColor(int start, int end, Color color);
        void setSelectable(bool val);
        void setHandCursor(bool val);
    public:
        winrt::event<winrt::delegate<Label*, int>> onTextClick;
    private:
        void ensureInteractiveHooks();
        bool isVisibleInTree();
        float ancestorScrollY() const;
        void clearSelection();
        void onDown(POINT pos, bool isRight);
        void onMove(POINT pos);
        void onUp(POINT pos, bool isRight);
        void onKey(UINT key);
        void onCursorEvent(bool* handled);
    private:
        Text* text{ nullptr };
        bool selectable{ false };
        bool handCursor{ false };
        bool isHover{ false };
        bool pressed{ false };
        bool dragging{ false };
        POINT pressPos{ 0, 0 };
        int selAnchor{ 0 };
        int selFocus{ 0 };
        winrt::event_token downTok{}, moveTok{}, upTok{}, keyTok{}, cursorTok{};
    };
}
