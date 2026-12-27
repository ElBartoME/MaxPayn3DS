// Included ahead of the sources that read the 3D slider in a hardware test build (see hwtest.c). Never part of a release.
#pragma once
#include <3ds.h>
float hwtest_slider(void);
#define osGet3DSliderState() hwtest_slider()
