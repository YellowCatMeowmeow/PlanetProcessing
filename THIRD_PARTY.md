# Runtime and source notices

PlanetProcessing uses shared Qt Core, Gui, Widgets, Concurrent, SVG and QPA plugins. Copyright The Qt Company Ltd. and other contributors. The Windows release uses Qt 6.8.3. The macOS application uses the Qt installation selected at build time. See the accompanying files in `licenses`, the [Qt source archives](https://download.qt.io/archive/qt/) and the [Qt licensing documentation](https://doc.qt.io/qt-6/licensing.html).

The Windows build uses Microsoft Visual C++, OpenMP, DirectX shader compiler runtime components, Windows Imaging Component and Windows SDK interfaces. The redistributable components are subject to their respective Microsoft terms.

The macOS build uses the LLVM OpenMP runtime and libtiff. The packaging script copies their license texts from the Homebrew installations into the application bundle's `Resources/licenses` directory.

The sharpening backend links Rust crates including Rayon, wgpu and RustFFT. The Windows release includes their transitive dependency notices under `licenses/Rust-Dependencies.txt`.

Hot-pixel detection and its frame types come from PlanetCapture. Copyright (c) 2026 PlanetCapture contributors. The original MIT notice is included in `licenses/PlanetCapture-MIT.txt`. Stacking and enhancement algorithms were migrated from the local SunMoonPlanetStack and SolarTimeLab projects. The stack project's original algorithm references are retained in its source directory.

PlanetProcessing performs the six applications' workbench operations with its bundled processors. Some video containers and animation export use the optional FFmpeg and FFprobe tools.

The ephemeris panel uses Astronomy Engine v2.1.19 by Don Cross. See [Astronomy Engine](https://github.com/cosinekitty/astronomy/tree/v2.1.19) and `licenses/Astronomy-Engine-MIT.txt`. Jupiter and Saturn use additional rotation-system constants from the [NMSU planetary constants tables](https://atmos.nmsu.edu/jsdap/encyclopediawork.html).

The satellite ephemerides for Mars, Saturn, and Uranus use XEphem libastro and its planetary data distributed with [PyEphem 4.2.1](https://pypi.org/project/ephem/4.2.1/). Copyright Elwood Downey and Brandon Rhodes. The MIT license accompanies the source distribution and is included in `licenses/libastro-MIT.txt`.

The IAU feature catalog contains adopted names, types, diameters, record numbers and east-positive, planetocentric KML point positions from the [USGS/IAU Gazetteer of Planetary Nomenclature GIS downloads](https://planetarynames.wr.usgs.gov/GIS_Downloads).

The atmospheric and albedo overlays use MeridianNative's derived catalog. Outer Planet Atmospheres Legacy data are credited to NASA, ESA, A. A. Simon and M. H. Wong and are available under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). MeridianNative reduced and traced profile boundaries and feature outlines from the [HST OPAL maps](https://doi.org/10.17909/T9G593). Mars overlays include simplified contours and caps from NASA PDS [Mars Global Surveyor TES albedo data](https://pds-geosciences.wustl.edu/missions/mgs/tesspecial.html). The Great Red Spot reference uses [Project Pluto and JUPOS longitude records](https://www.projectpluto.com/grs_lon.txt) and a dated drift estimate. The Neptune model includes MeridianNative's compact Triton state vectors from [NASA/JPL Horizons](https://ssd.jpl.nasa.gov/horizons/), sampled in the Neptune-centered geometric ICRF frame, with orbital interpolation.

Solar active-region positions may be imported from [NOAA's Solar Region Summary](https://www.spaceweather.gov/products/solar-region-summary). Solar recording transit search adapts the background subtraction and motion tracking workflow from the local SunLightCurve project.

The script processor embeds Lua 5.4.8. See [Lua](https://www.lua.org/) and `licenses/Lua-MIT.txt`.

The Drizzle kernel reconstruction and subpixel phase-coverage recommendation are adapted from [AstroDrizzle Studio](https://github.com/Fluorine7/AstroDrizzle-Studio/blob/1e3857a09c58ec51e65f26236f1755784f00cad8/core/drizzle.py). Copyright (c) 2026 Fluorine7. The original MIT notice is included in `licenses/AstroDrizzle-Studio-MIT.txt`.

The RGB translation and magnification fit and the raw Bayer lattice alignment adapt AstroDrizzle Studio's [local channel displacement model](https://github.com/Fluorine7/AstroDrizzle-Studio/blob/2e38ab4b1bbe69e47bfecb18a3f27bd656465f42/core/chromatic.py). The same MIT notice applies.

The optional red and blue sample centroid correction adapts [AstroDrizzle Studio's native Gaussian projection](https://github.com/Fluorine7/AstroDrizzle-Studio/blob/68ec7c84c48743423b7b801038c44a05f4aa8fb1/native/src/projection.cpp#L525-L583). It uses the same [MIT license](licenses/AstroDrizzle-Studio-MIT.txt).
