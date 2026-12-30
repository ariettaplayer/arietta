// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// "Neon Boulevard": a wet avenue at sunset, from two pictures of the same street, its lights off and on
// (scenes/). What the second has more is light, and the music gives it out: the windows of the towers are the
// two channels' spectra, the deep notes near and the high ones far, lit from the street up.
// "Neon Harbour" is made the same way: the bass runs along its rails as light, the treble is rain. "Arietta" is the mark as a lamp of glass: each side rises in its leg, bass and treble light the two tubes.
// The boulevard's signs and the
// car's lights go with the bass and with how loud it is; a hit of the bass comes down the
// street as light. "Soundstage" is drawn the same way without a picture: each band a light where it is heard.
#include <QImage>
#include <rhi/qrhi.h>

#include <memory>
#include <vector>

#include "city_light.h"

namespace city {
constexpr int kWide = 2688, kHigh = 1512;
enum Place { Boulevard, Harbour, Sign, Stage };
QImage dark(int place);                                  // the street with its lights off
QImage full(int place);                                  // and with all of them on
QImage map(int place);                                   // which note lights what, from how loud on (tools/scene_map.py)
QImage signs(int place);                                 // Arietta's own, as bright as they get
}

class City {
public:
	void init(QRhi* rhi, QRhiRenderPassDescriptor* target, int place = city::Boulevard);
	void draw(QRhiCommandBuffer* cb, QRhiRenderTarget* target, const CityLight& light);
	// False where the graphics card cannot do what this needs, or has no room for it (then it is asked again at the next
	// init); `ever` false where it never can. Then only the dark ground is drawn.
	bool works() const { return works_; }
	bool ever() const { return ever_; }

private:
	void release();
	bool made_once();
	bool sized(QSize s);
	struct Level {
		std::unique_ptr<QRhiTexture> tex;
		std::unique_ptr<QRhiTextureRenderTarget> rt;
		std::unique_ptr<QRhiBuffer> down_u, up_u;
		std::unique_ptr<QRhiShaderResourceBindings> down, up;
	};
	QRhi* rhi_ = nullptr;
	QRhiRenderPassDescriptor* target_rp_ = nullptr;
	bool works_ = false, ever_ = true, fresh_ = true;
	int place_ = city::Boulevard;
	QSize size_;
	std::unique_ptr<QRhiTexture> dark_, full_, map_, signs_, sharp_;
	std::unique_ptr<QRhiSampler> linear_, nearest_;
	std::unique_ptr<QRhiBuffer> scene_u_;
	std::unique_ptr<QRhiTextureRenderTarget> sharp_rt_;
	std::unique_ptr<QRhiRenderPassDescriptor> hdr_rp_;
	std::unique_ptr<QRhiShaderResourceBindings> scene_b_, show_b_;
	std::unique_ptr<QRhiGraphicsPipeline> scene_, down_, up_, show_;
	std::vector<Level> levels_;
};
