#include "renderer.h"
#include "unicode.h"

template<class T> static void SafeRelease(T*& p) {
    if(p) p->Release();
    p = nullptr;
}

static D2D1_COLOR_F ToColor(COLORREF c, float alpha = 1.0f) {
    return D2D1::ColorF(GetRValue(c) / 255.0f, GetGValue(c) / 255.0f, GetBValue(c) / 255.0f, alpha);
}

// ---------------------------------------------------------------------------
// 準備・後始末
// ---------------------------------------------------------------------------
bool Renderer::Init(HWND hwnd) {
    hwnd_ = hwnd;
    QueryPerformanceFrequency(&frequency_);
    if(FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &factory_))) return false;
    if(FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                  reinterpret_cast<IUnknown**>(&dwrite_)))) return false;

    // GDI 版と同じ行の高さ(px)になる大きさで、フォントの種類ごとに書式を作る。
    // 半角は kFontHeight、全角・記号は2セル幅に収まる kWideFontHeight
    struct { FontKind kind; const wchar_t* family; float height; } fonts[] = {
        {Narrow, kNarrowFontName, (float)kFontHeight},
        {Wide,   kWideFontName,   (float)kWideFontHeight},
        {Symbol, kSymbolFontName, (float)kWideFontHeight},
    };
    for(auto& f : fonts) {
        IDWriteTextFormat* format = nullptr;
        if(FAILED(dwrite_->CreateTextFormat(f.family, nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                EmSizeForHeight(f.family, f.height), L"ja-jp", &format))) return false;
        format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);         // セルの横の真ん中
        format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        formats_[f.kind] = format;
    }

    // 半角フォントのベースライン(セルの上端から)。全部の文字をこのベースラインにそろえる
    IDWriteTextLayout* probe = nullptr;
    if(FAILED(dwrite_->CreateTextLayout(L"M", 1, formats_[Narrow], (float)kCellWidth,
                                        (float)kCellHeight, &probe))) return false;
    DWRITE_LINE_METRICS line{};
    UINT32 lines = 0;
    probe->GetLineMetrics(&line, 1, &lines);
    baseline_ = line.baseline;
    probe->Release();
    return true;
}

void Renderer::Release() {
    for(auto& kv : shapes_) SafeRelease(kv.second.layout);
    shapes_.clear();
    DiscardTarget();
    for(auto& f : formats_) SafeRelease(f);
    SafeRelease(dwrite_);
    SafeRelease(factory_);
}

bool Renderer::CreateTarget() {
    if(target_) return true;
    RECT rc;
    GetClientRect(hwnd_, &rc);
    // DPI を 96 に固定して、DIP = px にする(セルの大きさは px で決めているため)
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(), 96.0f, 96.0f);
    D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps = D2D1::HwndRenderTargetProperties(
        hwnd_, D2D1::SizeU(std::max(1L, rc.right), std::max(1L, rc.bottom)));
    if(FAILED(factory_->CreateHwndRenderTarget(props, hwndProps, &target_))) return false;
    if(FAILED(target_->CreateSolidColorBrush(ToColor(kDefaultFg), &brush_))) {
        DiscardTarget();
        return false;
    }
    target_->QueryInterface(__uuidof(ID2D1DeviceContext), reinterpret_cast<void**>(&context_));
    return true;
}

void Renderer::DiscardTarget() {
    SafeRelease(context_);
    SafeRelease(brush_);
    SafeRelease(target_);
}

void Renderer::Resize(int width, int height) {
    if(target_) target_->Resize(D2D1::SizeU(std::max(1, width), std::max(1, height)));
}

// ---------------------------------------------------------------------------
// フォント
// ---------------------------------------------------------------------------

// 行の高さ(アセント + ディセント)が height px になる em の大きさ。
// GDI の CreateFontW(正の高さ) と同じ大きさにそろえるため
float Renderer::EmSizeForHeight(const wchar_t* family, float height) {
    IDWriteFontCollection* collection = nullptr;
    float em = height * 0.8f;   // フォントが見つからないときのおおよその値
    if(SUCCEEDED(dwrite_->GetSystemFontCollection(&collection))) {
        UINT32 index = 0;
        BOOL exists = FALSE;
        IDWriteFontFamily* fam = nullptr;
        IDWriteFont* font = nullptr;
        if(SUCCEEDED(collection->FindFamilyName(family, &index, &exists)) && exists &&
           SUCCEEDED(collection->GetFontFamily(index, &fam)) &&
           SUCCEEDED(fam->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                               DWRITE_FONT_STYLE_NORMAL, &font))) {
            DWRITE_FONT_METRICS m{};
            font->GetMetrics(&m);
            if(m.ascent + m.descent > 0) em = height * m.designUnitsPerEm / (m.ascent + m.descent);
        }
        SafeRelease(font);
        SafeRelease(fam);
        collection->Release();
    }
    return em;
}

// 全角は2セル幅に収まるフォントで描く。絵文字・記号は記号のフォント
Renderer::FontKind Renderer::KindOf(char32_t ch, int cells) {
    if(cells != 2) return Narrow;
    if(ch >= 0x1F000 || (ch >= 0x2190 && ch < 0x2C00)) return Symbol;
    return Wide;
}

// 1文字ぶんのレイアウトと、インクの範囲の中心。文字とフォントの種類ごとに1回だけ作る
const Renderer::GlyphShape& Renderer::Shape(char32_t ch, int cells) {
    FontKind kind = KindOf(ch, cells);
    uint64_t key = (uint64_t)ch | ((uint64_t)kind << 32) | ((uint64_t)cells << 40);
    auto it = shapes_.find(key);
    if(it != shapes_.end()) return it->second;

    GlyphShape shape;
    float boxW = (float)(cells * kCellWidth), boxH = (float)kCellHeight;
    shape.inkCX = boxW * 0.5f;
    shape.inkCY = boxH * 0.5f;
    wchar_t text[2];
    int length = ToUtf16(ch, text);
    if(SUCCEEDED(dwrite_->CreateTextLayout(text, length, formats_[kind], boxW, boxH, &shape.layout))) {
        DWRITE_LINE_METRICS line{};
        UINT32 lines = 0;
        shape.layout->GetLineMetrics(&line, 1, &lines);
        shape.originY = baseline_ - line.baseline;

        // インクの範囲: レイアウトの枠(boxW × boxH)からのはみ出しで表される
        DWRITE_OVERHANG_METRICS over{};
        if(SUCCEEDED(shape.layout->GetOverhangMetrics(&over))) {
            float left = -over.left, right = boxW + over.right;
            float top = -over.top, bottom = boxH + over.bottom;
            if(right > left && bottom > top) {
                shape.inkCX = (left + right) * 0.5f;
                shape.inkCY = shape.originY + (top + bottom) * 0.5f;
                // 横がセルの幅を少し(1px)より多くはみ出すなら、セルに収まるまで縮める
                float inkW = right - left;
                if(inkW > boxW + 1.0f) shape.fit = boxW / inkW;
            }
        }
    }
    return shapes_.emplace(key, shape).first->second;
}

void Renderer::InkCenter(char32_t ch, int cells, float& cx, float& cy) {
    const GlyphShape& shape = Shape(ch, cells);
    cx = shape.inkCX;
    cy = shape.inkCY;
}

// ---------------------------------------------------------------------------
// 描画
// ---------------------------------------------------------------------------
void Renderer::Draw(const TerminalScreen& screen, const VisualTerminal& visual,
                    const Selection& selection) {
    LARGE_INTEGER start;
    QueryPerformanceCounter(&start);
    if(!CreateTarget()) return;

    target_->BeginDraw();
    target_->SetTransform(D2D1::Matrix3x2F::Identity());
    target_->Clear(ToColor(kDefaultBg));

    // セルの背景と選択(静的)
    for(int y = 0; y < screen.Rows(); ++y) {
        for(int x = 0; x < screen.Columns(); ++x) {
            const TerminalCell& cell = screen.CellAt(x, y);
            bool selected = selection.ContainsCell(screen, x, y);
            if(cell.bg == kDefaultBg && !selected) continue;
            brush_->SetColor(ToColor(selected ? kSelectionBg : cell.bg));
            brush_->SetOpacity(1.0f);
            target_->FillRectangle(D2D1::RectF((float)(x * kCellWidth), (float)(y * kCellHeight),
                (float)((x + 1) * kCellWidth), (float)((y + 1) * kCellHeight)), brush_);
        }
    }

    // 文字: インクの中心を支点に拡大し、不透明度つきで重ねる
    visual.CollectGlyphs(list_);
    for(const GlyphDraw& d : list_) {
        if(d.look.alpha <= 0.0f) continue;
        const GlyphShape& shape = Shape(d.ch, d.cells);
        if(!shape.layout) continue;
        brush_->SetColor(ToColor(d.look.color));
        brush_->SetOpacity(std::clamp(d.look.alpha, 0.0f, 1.0f));
        float scale = d.look.scale * shape.fit;
        if(scale != 1.0f) {
            target_->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale,
                D2D1::Point2F(d.x + shape.inkCX, d.y + shape.inkCY)));
        } else {
            target_->SetTransform(D2D1::Matrix3x2F::Identity());
        }
        target_->DrawTextLayout(D2D1::Point2F(d.x, d.y + shape.originY), shape.layout, brush_,
                                D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    }
    target_->SetTransform(D2D1::Matrix3x2F::Identity());

    // パーティクル: 加算合成(重なるほど明るくなる)。淡く大きな光と、明るい芯を重ねて丸く光らせる
    visual.CollectParticles(particles_);
    if(!particles_.empty()) {
        if(context_) context_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
        for(const ParticleDraw& p : particles_) {
            if(p.alpha <= 0.0f || p.radius <= 0.0f) continue;
            D2D1_POINT_2F c = D2D1::Point2F(p.x, p.y);
            brush_->SetColor(ToColor(p.color));
            brush_->SetOpacity(std::clamp(p.alpha * 0.18f, 0.0f, 1.0f));
            target_->FillEllipse(D2D1::Ellipse(c, p.radius * 3.0f, p.radius * 3.0f), brush_);
            brush_->SetOpacity(std::clamp(p.alpha, 0.0f, 1.0f));
            target_->FillEllipse(D2D1::Ellipse(c, p.radius, p.radius), brush_);
        }
        if(context_) context_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    }

    // 影のカーソル: 落ち着き待ちの間、いまのカーソル位置に薄く出す
    if(visual.GhostAlpha() > 0.0f) {
        float gx = std::floor(visual.GhostDrawX() + 0.5f), gy = std::floor(visual.GhostDrawY() + 0.5f);
        brush_->SetColor(ToColor(RGB(220, 220, 240)));
        brush_->SetOpacity(std::clamp(visual.GhostAlpha(), 0.0f, 1.0f));
        target_->FillRectangle(D2D1::RectF(gx, gy + 2, gx + 2, gy + kCellHeight - 2), brush_);
    }

    // カーソル(ビーム)
    if(visual.CursorDrawn()) {
        float cx = std::floor(visual.CursorDrawX() + 0.5f), cy = std::floor(visual.CursorDrawY() + 0.5f);
        brush_->SetColor(ToColor(RGB(220, 220, 240)));
        brush_->SetOpacity(1.0f);
        target_->FillRectangle(D2D1::RectF(cx, cy + 2, cx + 2, cy + kCellHeight - 2), brush_);
    }

    // 描画先が失われた(ディスプレイの変更など)ら、次の Draw で作り直す
    LARGE_INTEGER beforeEnd;
    QueryPerformanceCounter(&beforeEnd);
    if(target_->EndDraw() == D2DERR_RECREATE_TARGET) DiscardTarget();

    LARGE_INTEGER end;
    QueryPerformanceCounter(&end);
    lastDrawMs = (end.QuadPart - start.QuadPart) * 1000.0 / frequency_.QuadPart;
    lastEndDrawMs = (end.QuadPart - beforeEnd.QuadPart) * 1000.0 / frequency_.QuadPart;
    lastGlyphs = (int)list_.size();
}
