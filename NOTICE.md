SPDX-License-Identifier: Apache-2.0

Copyright (c) 2026 iisacc

iiSharedCanvas is licensed under the Apache License 2.0. The complete license text is included in LICENSE.

This license matches the Apache 2.0 license of the required iiPaintEngine
dependency.

Working-file persistence additionally links the platform-provided SQLite
library, whose delivered code is dedicated to the public domain. No SQLite
source is vendored here. See docs/DEPENDENCIES.md for the dependency review.

SVGZ support links the platform/package-provided zlib under the zlib license.
OpenRaster ZIP reading links the platform/package-provided libzip under its
BSD-3-Clause license. No libzip source is vendored. Its optional codec runtime
dependencies retain their own licenses and must accompany deployed binaries.
Existing Qt image plugins retain their Qt and third-party codec licenses.
PSD Smart Object export reuses Qt PDF writing. Optional psd-tools development
verification is not a product dependency and is not redistributed here.
The optional video adapter executes a separately supplied FFmpeg/ffprobe build;
no FFmpeg binary or source is redistributed by this package. Its LGPL/GPL terms
depend on the supplied build. See docs/DEPENDENCIES.md for packaging boundaries. Boost.Multiprecision 1.89 and Boost.Config are distributed under the Boost Software License 1.0; their unmodified license accompanies the package.
