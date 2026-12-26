#pragma once
#include <QStringList>

inline bool supportsFramewiseProcessing(const QString& operation){
    static const QStringList operations{
        "layer-recipe","crop","debayer","panel-perspective","panel-canvas","panel-swap","panel-clone","panel-arithmetic",
        "panel-dimensions","panel-levels","panel-resample","panel-spectrum","panel-notch","panel-kernel","panel-psf-apply",
        "menu-orient","menu-bin","menu-resize","menu-translate","menu-rotate","menu-gaussian","menu-median",
        "menu-impulse","menu-vancittert","menu-invert","menu-gamma","menu-rgb-gain","menu-saturation","menu-threshold",
        "wavelet","wiener","rl","unsharp","rgbalign","rgb-shift","register","difference","lrgb","rgb-combine","resize",
        "wavelet-layers","rwv-wavelets","local-enhance","registax-original","registax-filter",
        "astro-equalize","astro-hsl","astro-local","astro-hdr","astro-noise","astro-motion","imppg-awb","imppg-exposure",
        "imppg-channel","imppg-channel-settings","imppg-align-rgb","imppg-normal","imppg-rl","imppg-usm",
        "imppg-fixed-usm","imppg-curve","imppg-points","background-plane","banding","chroma","stretch","autostf",
        "extract-channel","diskgrid","disk-calibration","saturn-rings","diskmap","solar-colorize"
    };
    return operations.contains(operation);
}

inline bool supportsSolarDetailProcessing(const QString& operation){
    static const QStringList otherStagesOrProducts{
        "layer-recipe","crop","debayer","panel-perspective","panel-canvas","panel-swap","panel-arithmetic",
        "panel-dimensions","panel-levels","panel-resample","panel-spectrum","menu-orient","menu-bin",
        "menu-resize","menu-translate","menu-rotate","menu-invert","menu-gamma","menu-rgb-gain",
        "menu-saturation","menu-threshold","rgbalign","rgb-shift","register","difference","lrgb","rgb-combine",
        "resize","astro-hsl","imppg-awb","imppg-exposure","imppg-channel","imppg-channel-settings",
        "imppg-align-rgb","imppg-normal","imppg-curve","imppg-points","stretch","autostf","extract-channel",
        "diskgrid","disk-calibration","saturn-rings","diskmap","solar-colorize"
    };
    return supportsFramewiseProcessing(operation)&&!otherStagesOrProducts.contains(operation);
}
