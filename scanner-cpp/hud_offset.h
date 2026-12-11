#ifndef HUD_OFFSET_H
#define HUD_OFFSET_H

// HUD要素の座標定義 (正規化済み 1920x1080 座標空間)
// タイマー左上を基準とした相対座標

namespace hud_offset
{
    constexpr int TIMER_TOP_X = 912;        // タイマーテンプレート左上の初期X座標
    constexpr int TIMER_TOP_Y = 45;         // タイマーテンプレート左上の初期Y座標
    constexpr int HP_GAUGE_P1 = -745;       // HPゲージ P1 Xオフセット (タイマー左上から)
    constexpr int HP_GAUGE_P2 = 133;        // HPゲージ P2 Xオフセット (タイマー左上から)
    constexpr int HP_GAUGE_Y = 15;          // HPゲージ Yオフセット (タイマー上端から)
    constexpr int DRIVE_GAUGE_P1 = -352;    // ドライブゲージ P1 Xオフセット (タイマー左上から)
    constexpr int DRIVE_GAUGE_P2 = 112;     // ドライブゲージ P2 Xオフセット (タイマー左上から)
    constexpr int DRIVE_GAUGE_Y = 65;       // ドライブゲージ Yオフセット (タイマー上端から)
    constexpr int CTRL_ICON_P1_X = -705;    // 操作タイプアイコン P1 Xオフセット
    constexpr int CTRL_ICON_P2_X = 765;     // 操作タイプアイコン P2 Xオフセット
    constexpr int CTRL_ICON_Y = -27;        // 操作タイプアイコン Yオフセット
    constexpr int CHAR_NAME_P1_X = -896;    // キャラ名 P1 Xオフセット
    constexpr int CHAR_NAME_P2_RIGHT = 994; // キャラ名 P2 右端Xオフセット
    constexpr int CHAR_NAME_Y = -18;        // キャラ名 Yオフセット
    constexpr int SA_NUMBER_Y = 963;        // SA数字「0」の初期Y座標 (絶対座標、1080基準)
    constexpr int SA_GAUGE_Y = 22;          // SAゲージ Yオフセット（数字「0」から +24 が SA ゲージ左上）
    constexpr int FRAME_METER_Y = 799;      // フレームメーター Y座標 (絶対座標)
}

#endif // HUD_OFFSET_H