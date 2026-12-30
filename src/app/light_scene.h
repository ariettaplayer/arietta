// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Pictures made of light, on any graphics interface Qt has: layers of what shines, added up in more light than a screen has,
// the glow round it, and both brought to what a screen shows. What is where the shaders read from the picture's own numbers
// (LightFrame), so nothing is kept on the card from one frame to the next.
#include <QSize>
#include <rhi/qrhi.h>

#include <array>
#include <memory>
#include <vector>

struct LightLayer {
	const char *vert, *frag;
	enum How {
		Covers,        // what is there already is gone
		Adds,
		Stands,        // covers, and hides what lies behind it
		AddsInFront,   // adds, where nothing stands before it
	} how;
};
// What a picture is made of. The shaders of a layer read its number in `what.x`.
struct LightPlan {
	std::vector<LightLayer> layers;
	QSize numbers{1, 1};             // four to a place
	bool clear = false;              // laid over what is under it as light (else it is the whole picture)
};
struct LightFrame {
	struct Draw { int vertices = 0, instances = 1; };
	std::vector<Draw> draws;         // of each layer
	std::vector<float> numbers;      // LightPlan::numbers of them, four each, row after row
	std::array<float, 48> more{};
	float glow = 0.5f, light = 1.7f;
};

class LightScene {
public:
	void init(QRhi* rhi, QRhiRenderPassDescriptor* target, const LightPlan& plan);
	// False where the graphics card cannot do what this needs, or has no room for it (then it is asked again at the next
	// init); `ever` false where it never can. Then only the dark ground is drawn.
	bool works() const { return works_; }
	bool ever() const { return ever_; }
	void draw(QRhiCommandBuffer* cb, QRhiRenderTarget* target, const LightFrame& frame);

private:
	void release();
	bool made_once();
	bool sized(QSize s);
	struct Level {
		std::unique_ptr<QRhiTexture> tex;
		std::unique_ptr<QRhiTextureRenderTarget> rt, up_rt;
		std::unique_ptr<QRhiBuffer> down_u, up_u;
		std::unique_ptr<QRhiShaderResourceBindings> down, up;
	};
	struct Layer {
		std::unique_ptr<QRhiBuffer> u;
		std::unique_ptr<QRhiShaderResourceBindings> b;
		std::unique_ptr<QRhiGraphicsPipeline> p;
	};
	QRhi* rhi_ = nullptr;
	QRhiRenderPassDescriptor* target_rp_ = nullptr;
	LightPlan plan_;
	bool works_ = false, ever_ = true;
	QSize size_;
	std::unique_ptr<QRhiTexture> numbers_, sharp_;
	std::unique_ptr<QRhiRenderBuffer> depth_;
	std::unique_ptr<QRhiSampler> linear_, nearest_;
	std::unique_ptr<QRhiTextureRenderTarget> sharp_rt_;
	std::unique_ptr<QRhiRenderPassDescriptor> sharp_rp_, glow_rp_, up_rp_;
	std::unique_ptr<QRhiBuffer> show_u_;
	std::unique_ptr<QRhiShaderResourceBindings> show_b_;
	std::unique_ptr<QRhiGraphicsPipeline> down_, up_, show_;
	std::vector<Layer> layers_;
	std::vector<Level> levels_;
};
