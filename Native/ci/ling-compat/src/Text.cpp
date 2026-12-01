#include "pch.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <vector>
#include "../include/Text.h"
#include "../include/WinBase.h"
#include "../include/D2D.h"

namespace Ling {

    Text::Text(WinBase* win) : Node(win)
    {
        YGNodeSetContext(this->node, this);
        YGNodeSetMeasureFunc(this->node, &Text::measureCB);
    }

    Text::~Text()
    {
    }

    // 契约：measureFunc 必须是纯函数 —— 只读当前节点的度量信息并返回尺寸，
    // 不得修改 style、不得创建/销毁 Composition 资源。否则会在同一次
    // CalculateLayout 内触发 yoga 的重测量循环上限，导致后续兄弟节点的布局
    // 输出为“未完成的中间状态”，视觉上表现为最后一条节点被截掉一半。
    YGSize Text::measureCB(YGNodeConstRef node, float, YGMeasureMode, float, YGMeasureMode)
    {
        auto self = static_cast<Text*>(YGNodeGetContext(node));
        if (!self->textLayout) return { 0.f, 0.f };
        DWRITE_TEXT_METRICS m{};
        self->textLayout->GetMetrics(&m);
        // 向上取整到整像素，返回给 yoga 用于布局（下游会得到整数 x/y）。
        return { std::ceil(m.width), std::ceil(m.height) };
    }

    void Text::makeLayout()
    {
        auto d2d = D2D::get();
        if (!d2d || !d2d->dwriteFactory) return;
        auto format = d2d->getTextFormat(fontFamily);
        d2d->dwriteFactory->CreateTextLayout(text.data(), static_cast<UINT32>(text.length()), format, FLT_MAX, FLT_MAX, textLayout.ReleaseAndGetAddressOf());
        if (!textLayout) return;
        const DWRITE_TEXT_RANGE fullRange{ 0u, UINT32_MAX };
        textLayout->SetFontSize(fontSize * win->dpi, fullRange);
        textLayout->SetFontWeight(fontWeight, fullRange);
        if (!fontFamily.empty()) {
            // format 已经是对应集合的了，这句是为了在同一集合内指定具体族名
            // （比如系统集合里从默认的雅黑换成别的）
            textLayout->SetFontFamilyName(fontFamily.data(), fullRange);
        }
    }

    void Text::setText(const std::wstring& text)
    {
        this->text = text;
        rangeStart = 0;
        rangeEnd = 0;
        selStart = 0;
        selEnd = 0;
        makeLayout();
        YGNodeMarkDirty(node);
        win->refresh();
    }

    std::wstring Text::getText()
    {
        return text;
    }

    void Text::setFontSize(float val)
    {
        this->fontSize = val;
        if (textLayout.Get()) {
            textLayout->SetFontSize(fontSize * win->dpi, DWRITE_TEXT_RANGE{ 0u, UINT32_MAX });
        }
        YGNodeMarkDirty(node);
        if (surface) paint();
    }

    void Text::setFontFamily(const std::wstring& val)
    {
        this->fontFamily = val;
        // 换族名可能意味着换字体集合（图标字体自成一个集合），只改 layout 上的族名不够，
        // 那样在系统集合里找不到图标字体，会退回默认字体显示成方块
        if (textLayout.Get()) makeLayout();
        YGNodeMarkDirty(node);
        if (surface) paint();
    }

    void Text::setFontWeight(int weight)
    {
        auto w = static_cast<DWRITE_FONT_WEIGHT>((std::max)(1, (std::min)(999, weight)));
        if (this->fontWeight == w) return;
        this->fontWeight = w;
        if (textLayout.Get()) {
            textLayout->SetFontWeight(fontWeight, DWRITE_TEXT_RANGE{ 0u, UINT32_MAX });
        }
        YGNodeMarkDirty(node);
        if (surface) paint();
        win->refresh();
    }

    void Text::setColor(Color color)
    {
        if (this->color == color) return;
        this->color = color;
        if (surface) paint();
    }

    void Text::setTextRangeColor(int start, int end, Color color)
    {
        if (end <= start) {
            if (rangeStart == 0 && rangeEnd == 0) return;
            rangeStart = 0;
            rangeEnd = 0;
        }
        else {
            const int s = (std::max)(0, start);
            if (rangeStart == s && rangeEnd == end && rangeColor == color) return;
            rangeStart = s;
            rangeEnd = end;
            rangeColor = color;
        }
        if (surface) paint();
        win->refresh();
    }

    void Text::setSelection(int start, int end)
    {
        if (end <= start) {
            start = 0;
            end = 0;
        }
        else {
            start = (std::max)(0, start);
        }
        if (selStart == start && selEnd == end) return;
        selStart = start;
        selEnd = end;
        if (surface) paint();
        else win->refresh();
    }

    int Text::hitTestCaret(float localX, float localY) const
    {
        if (!textLayout || text.empty()) return 0;
        BOOL isTrailingHit{ FALSE }, isInside{ FALSE };
        DWRITE_HIT_TEST_METRICS hm{};
        if (FAILED(textLayout->HitTestPoint(localX, localY, &isTrailingHit, &isInside, &hm))) {
            return 0;
        }
        int index = static_cast<int>(hm.textPosition);
        if (isTrailingHit) index += static_cast<int>(hm.length);
        return std::clamp(index, 0, static_cast<int>(text.length()));
    }

    int Text::hitTestChar(float localX, float localY, bool* outInside) const
    {
        if (outInside) *outInside = false;
        if (!textLayout || text.empty()) return 0;
        BOOL isTrailingHit{ FALSE }, isInside{ FALSE };
        DWRITE_HIT_TEST_METRICS hm{};
        if (FAILED(textLayout->HitTestPoint(localX, localY, &isTrailingHit, &isInside, &hm))) {
            return 0;
        }
        if (outInside) *outInside = (isInside != FALSE);
        return static_cast<int>(hm.textPosition);
    }

    void Text::onDpiChanged()
    {
        if (textLayout.Get()) {
            textLayout->SetFontSize(fontSize * win->dpi, DWRITE_TEXT_RANGE{ 0u, UINT32_MAX });
            YGNodeMarkDirty(node);
        }
    }

    void Text::layout()
    {
        Node::layout();
        paint();
    }

    void Text::paintSelection(ID2D1DeviceContext* ctx)
    {
        if (!ctx || !textLayout || selEnd <= selStart || text.empty()) return;
        const int len = static_cast<int>(text.length());
        const int s = std::clamp(selStart, 0, len);
        const int e = std::clamp(selEnd, 0, len);
        if (e <= s) return;

        UINT32 count{ 0 };
        textLayout->HitTestTextRange(static_cast<UINT32>(s), static_cast<UINT32>(e - s),
            0.f, 0.f, nullptr, 0, &count);
        if (count == 0) return;
        std::vector<DWRITE_HIT_TEST_METRICS> metrics(count);
        if (FAILED(textLayout->HitTestTextRange(static_cast<UINT32>(s), static_cast<UINT32>(e - s),
            0.f, 0.f, metrics.data(), count, &count))) {
            return;
        }
        ComPtr<ID2D1SolidColorBrush> selBrush;
        ctx->CreateSolidColorBrush(selectionBgColor.getD2DColor(), selBrush.GetAddressOf());
        if (!selBrush) return;
        for (UINT32 i = 0; i < count; ++i) {
            const auto& m = metrics[i];
            ctx->FillRectangle(D2D1::RectF(m.left, m.top, m.left + m.width, m.top + m.height), selBrush.Get());
        }
    }

    void Text::paint()
    {
        // 此时 w/h 已经是 measureCB 返回的整数像素，一次到位创建/resize。
        const int pxW = static_cast<int>(w);
        const int pxH = static_cast<int>(h);
        if (pxW <= 0 || pxH <= 0 || !textLayout) return;
        if (!surface) {
            auto d2d = D2D::get();
            surface = d2d->createDrawingSurface(win->compositor, static_cast<float>(pxW), static_cast<float>(pxH));
            auto brush = win->compositor.CreateSurfaceBrush(surface);
            visual.Brush(brush);
        }
        else {
            auto sz = surface.SizeInt32();
            if (sz.Width != pxW || sz.Height != pxH) {
                surface.Resize({ pxW, pxH });
            }
        }

        auto s = surface.as<ABI::Windows::UI::Composition::ICompositionDrawingSurfaceInterop>();
        ComPtr<ID2D1DeviceContext> ctx;
        POINT offset{};
        if (FAILED(s->BeginDraw(nullptr, __uuidof(ID2D1DeviceContext), reinterpret_cast<void**>(ctx.GetAddressOf()), &offset)) || !ctx) {
            return;
        }
        auto trans = D2D1::Matrix3x2F::Translation(static_cast<float>(offset.x), static_cast<float>(offset.y));
        ctx->SetTransform(trans);
        ctx->Clear(0);    // surface 只画字，背景由外层容器负责

        paintSelection(ctx.Get());

        ComPtr<ID2D1SolidColorBrush> brush;
        ctx->CreateSolidColorBrush(color.getD2DColor(), brush.GetAddressOf());

        ComPtr<ID2D1SolidColorBrush> rangeBrush;
        if (rangeEnd > rangeStart && !text.empty()) {
            const int len = static_cast<int>(text.length());
            const int rs = std::clamp(rangeStart, 0, len);
            const int re = std::clamp(rangeEnd, 0, len);
            if (re > rs) {
                ctx->CreateSolidColorBrush(rangeColor.getD2DColor(), rangeBrush.GetAddressOf());
                if (rangeBrush) {
                    textLayout->SetDrawingEffect(rangeBrush.Get(),
                        DWRITE_TEXT_RANGE{ static_cast<UINT32>(rs), static_cast<UINT32>(re - rs) });
                }
            }
        }

        // metric = surface 尺寸，从 (0,0) 起画即可
        if (brush) {
            ctx->DrawTextLayout({ 0.f, 0.f }, textLayout.Get(), brush.Get());
        }

        if (rangeBrush) {
            textLayout->SetDrawingEffect(nullptr, DWRITE_TEXT_RANGE{ 0u, UINT32_MAX });
        }

        s->EndDraw();
    }
}
