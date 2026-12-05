// SPDX-License-Identifier: Apache-2.0
// emoji.h — カラーで描く絵文字の判定と、光る絵文字の光り方
//
// 絵文字には「それ自体が光るもの」(☀ 💡 🔥 ⭐ ⚡ …)と、そうでないもの(🍎 🐱 📁)がある。
// 光るものは、出た瞬間に明るさが 1.0 を大きく超えて(HDR)、ブルームとレンズフレアを起こし、
// 種類ごとの動き(炎のゆらめき、星のきらめき、稲妻の一瞬の閃光)をしながら、ゆっくり落ち着く。
// ずっと光っていると読むのに邪魔で、レンズフレアのゴーストも画面に残り続けるので
// (ふつうの文字は変えない、という方針)、落ち着いた後は光らない(steady = 1)。
//
// 明るさは「絵文字の色にかける倍率」で、時間 t(tick)の関数(ほかの効果と同じ)。
#pragma once
#include "common.h"

// カラーの絵文字として描く文字か(2セル幅で、絵文字として表示するのが既定の文字)。
// 矢印や ★ のような記号(U+2190〜2BFF の多く)は、端末の記号として白黒のまま描く
inline bool IsColorEmoji(char32_t c) {
    if(c >= 0x1F000 && c <= 0x1FAFF) return true;
    switch(c) {
    case 0x231A: case 0x231B: case 0x23E9: case 0x23EA: case 0x23EB: case 0x23EC: case 0x23F0: case 0x23F3:
    case 0x25FD: case 0x25FE: case 0x2614: case 0x2615: case 0x267F: case 0x2693: case 0x26A1:
    case 0x26AA: case 0x26AB: case 0x26BD: case 0x26BE: case 0x26C4: case 0x26C5: case 0x26CE: case 0x26D4:
    case 0x26EA: case 0x26F2: case 0x26F3: case 0x26F5: case 0x26FA: case 0x26FD: case 0x2705: case 0x270A:
    case 0x270B: case 0x2728: case 0x274C: case 0x274E: case 0x2753: case 0x2754: case 0x2755: case 0x2757:
    case 0x2795: case 0x2796: case 0x2797: case 0x27B0: case 0x27BF: case 0x2B1B: case 0x2B1C: case 0x2B50:
    case 0x2B55:
        return true;
    }
    return c >= 0x2648 && c <= 0x2653;   // 星座
}

// 光る絵文字の光り方
enum class EmojiLightMode {
    Steady,     // 光の山から、なめらかに落ち着く(電球、太陽)
    Flicker,    // 炎のようにゆらめきながら落ち着く(炎、ろうそく)
    Twinkle,    // ときどき鋭くきらめきながら落ち着く(星、きらきら)
    Flash,      // 一瞬だけ強烈に光り、すぐ引く(稲妻、爆発)
    Pulse,      // 一定の間隔で明滅しながら落ち着く(警告灯)
};

struct EmojiLight {
    EmojiLightMode mode = EmojiLightMode::Steady;
    float peak = 3.0f;      // 出た瞬間の明るさ(倍率)
    float steady = 1.0f;    // 落ち着いた後の明るさ。1 なら光らない
    float decay = 90.0f;    // 山から落ち着くまでの時定数(tick)
};

// 光る絵文字なら、その光り方(光らないなら nullptr)
inline const EmojiLight* EmojiLightOf(char32_t c) {
    using M = EmojiLightMode;
    static const EmojiLight sun{M::Steady, 2.0f, 1.0f, 110.0f};
    static const EmojiLight bulb{M::Steady, 1.9f, 1.0f, 90.0f};
    static const EmojiLight moon{M::Steady, 1.8f, 1.0f, 110.0f};
    static const EmojiLight rainbow{M::Steady, 1.7f, 1.0f, 110.0f};
    static const EmojiLight fire{M::Flicker, 2.0f, 1.0f, 140.0f};
    static const EmojiLight candle{M::Flicker, 1.8f, 1.0f, 160.0f};
    static const EmojiLight star{M::Twinkle, 2.0f, 1.0f, 120.0f};
    static const EmojiLight sparkle{M::Twinkle, 2.3f, 1.0f, 110.0f};
    static const EmojiLight gem{M::Twinkle, 1.7f, 1.0f, 100.0f};
    static const EmojiLight bolt{M::Flash, 3.5f, 1.0f, 20.0f};
    static const EmojiLight boom{M::Flash, 3.0f, 1.0f, 26.0f};
    static const EmojiLight siren{M::Pulse, 2.0f, 1.0f, 200.0f};
    static const EmojiLight good{M::Flash, 1.9f, 1.0f, 60.0f};    // ✅ 🆗 など: 出たことに気づかせる
    static const EmojiLight bad{M::Flash, 2.1f, 1.0f, 70.0f};     // ❌ ⛔ など
    static const EmojiLight party{M::Twinkle, 1.8f, 1.0f, 90.0f};
    static const EmojiLight rocket{M::Flicker, 1.8f, 1.0f, 80.0f};
    switch(c) {
    case 0x1F31E: case 0x1F506: case 0x1F505: return &sun;          // 🌞 🔆 🔅
    case 0x1F4A1: case 0x1F526: return &bulb;                        // 💡 🔦
    case 0x1F315: case 0x1F319: case 0x1F31B: case 0x1F31C: case 0x1F31D: return &moon;   // 🌕 🌙 🌛 🌜 🌝
    case 0x1F308: return &rainbow;                                   // 🌈
    case 0x1F525: case 0x1F3EE: case 0x1FA94: return &fire;          // 🔥 🏮 🪔
    case 0x1F56F: return &candle;                                    // 🕯
    case 0x2B50: case 0x1F31F: case 0x1F320: case 0x1F4AB: return &star;   // ⭐ 🌟 🌠 💫
    case 0x2728: case 0x1F386: case 0x1F387: return &sparkle;        // ✨ 🎆 🎇
    case 0x1F48E: case 0x1F52E: return &gem;                         // 💎 🔮
    case 0x26A1: return &bolt;                                       // ⚡
    case 0x1F4A5: return &boom;                                      // 💥
    case 0x1F6A8: return &siren;                                     // 🚨
    case 0x2705: case 0x1F197: case 0x2714: return &good;            // ✅ 🆗
    case 0x274C: case 0x274E: case 0x26D4: case 0x1F6AB: return &bad; // ❌ ❎ ⛔ 🚫
    case 0x1F389: case 0x1F38A: return &party;                       // 🎉 🎊
    case 0x1F680: return &rocket;                                    // 🚀
    }
    return nullptr;
}

// ゆらめき・きらめきが続く時間(tick)。これを過ぎたら steady のまま動かない(描き直しも要らない)
constexpr float kEmojiLightTicks = 480.0f;   // 2秒

// 時間 t(出てから。tick)での明るさの倍率。t >= kEmojiLightTicks なら steady
inline float EmojiGlow(const EmojiLight& l, float t) {
    if(t < 0.0f) return 1.0f;
    if(t >= kEmojiLightTicks) return l.steady;
    // 山: 3tick で立ち上がり、時定数 decay で steady へ落ち着く
    float rise = std::min(1.0f, t / 3.0f);
    float env = std::exp(-std::max(0.0f, t - 3.0f) / l.decay);
    float glow = l.steady + (l.peak - l.steady) * env * rise;
    if(t < 3.0f) glow = 1.0f + (glow - 1.0f) * rise;
    // 動き: 終わりへ向けて弱め、kEmojiLightTicks でちょうど 0 にする(steady へ途切れずにつなぐ)
    float fade = 1.0f - t / kEmojiLightTicks;
    float amp = (l.peak - 1.0f) * 0.5f * fade * (0.4f + 0.6f * env);
    const float tau = 6.2831853f;
    switch(l.mode) {
    case EmojiLightMode::Steady:
    case EmojiLightMode::Flash:
        break;
    case EmojiLightMode::Flicker: {
        // 周期の合わない3つの波を重ねて、不規則なゆらめきにする
        float n = 0.5f * std::sin(t * tau / 37.0f) + 0.3f * std::sin(t * tau / 23.0f + 1.3f) +
                  0.2f * std::sin(t * tau / 11.0f + 2.1f);
        glow += amp * 0.6f * n;
        break;
    }
    case EmojiLightMode::Twinkle: {
        // ときどき鋭く光る(sin を高い次数で尖らせる)
        float s = 0.5f + 0.5f * std::sin(t * tau / 70.0f);
        float s2 = 0.5f + 0.5f * std::sin(t * tau / 43.0f + 2.0f);
        glow += amp * (std::pow(s, 12.0f) + 0.7f * std::pow(s2, 16.0f));
        break;
    }
    case EmojiLightMode::Pulse: {
        float s = 0.5f + 0.5f * std::cos(t * tau / 60.0f);   // 0.25秒ごとに明滅
        glow += amp * (s - 0.5f) * 1.6f;
        break;
    }
    }
    return std::max(glow, 0.0f);
}
