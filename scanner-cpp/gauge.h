#ifndef GAUGE_H
#define GAUGE_H

#include "sa_gauge.h"
#include "hp_gauge.h"
#include "drive_gauge.h"
#include <opencv2/core.hpp>

namespace st6
{

    // フレーム全体のゲージ読み取り結果 (3つの検出器の結果を集約)
    struct FrameGauges
    {
        // HP Gauge
        HpGaugeReading hp_p1;
        HpGaugeReading hp_p2;

        // Drive Gauge
        DriveGaugeReading drive_p1;
        DriveGaugeReading drive_p2;

        // SA Gauge
        SaGaugeReading sa_p1;
        SaGaugeReading sa_p2;
    };

    // 統合ゲージ設定 (各検出器の設定をまとめたもの)
    struct GaugeConfig
    {
        SaGaugeConfig sa_config;
        HpGaugeConfig hp_config;
        DriveGaugeConfig drive_config;
    };

} // namespace st6

#endif // GAUGE_H
