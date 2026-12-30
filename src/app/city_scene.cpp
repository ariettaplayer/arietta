// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "city_scene.h"

#include "card_made.h"

#include <QFile>

#include <algorithm>
#include <cmath>

namespace {
QShader shader(const char* name) {
	QFile f(QStringLiteral(":/arietta/shaders/") + QLatin1String(name) + QStringLiteral(".qsb"));
	if (!f.open(QIODevice::ReadOnly)) return {};
	return QShader::fromSerialized(f.readAll());
}
struct SceneU { float size[4], level[4], sides[4], more[4], rise[4], quick[4], left[60], right[60], trail[2][60], last[2][20], stage[120][2], width[120], plot[4], keys[2][24]; };
struct FullU { float texel[4], flip[4]; };
using B = QRhiShaderResourceBinding;
}  // namespace

void City::release() {
	show_.reset(); up_.reset(); down_.reset(); scene_.reset(); show_b_.reset(); scene_b_.reset();
	levels_.clear();
	sharp_rt_.reset(); hdr_rp_.reset(); scene_u_.reset(); nearest_.reset(); linear_.reset();
	sharp_.reset(); signs_.reset(); map_.reset(); full_.reset(); dark_.reset();
	rhi_ = nullptr; size_ = {};
}

void City::init(QRhi* rhi, QRhiRenderPassDescriptor* target, int place) {
	if (works_ && rhi_ == rhi && target_rp_ == target && place_ == place) return;
	release();
	place_ = place;
	rhi_ = rhi;
	target_rp_ = target;
	ever_ = rhi->isTextureFormatSupported(QRhiTexture::RGBA16F, QRhiTexture::RenderTarget);
	works_ = ever_ && made_once();
	if (!works_) release();
	fresh_ = true;
}

bool City::made_once() {
	for (auto* t : {&dark_, &full_, &map_, &signs_}) {
		t->reset(rhi_->newTexture(QRhiTexture::RGBA8, (place_ == city::Stage ? QSize(4, 4) : QSize(city::kWide, city::kHigh)) / (t == &map_ ? 2 : 1)));
		if (!card::made(*t)) return false;
	}
	linear_.reset(rhi_->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None, QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
	if (!card::made(linear_)) return false;
	nearest_.reset(rhi_->newSampler(QRhiSampler::Nearest, QRhiSampler::Nearest, QRhiSampler::None, QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
	if (!card::made(nearest_)) return false;
	scene_u_.reset(rhi_->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, sizeof(SceneU)));
	if (!card::made(scene_u_)) return false;
	scene_b_.reset(rhi_->newShaderResourceBindings());
	scene_b_->setBindings({B::uniformBuffer(0, B::VertexStage | B::FragmentStage, scene_u_.get()), B::sampledTexture(1, B::FragmentStage, dark_.get(), linear_.get()),
	                       B::sampledTexture(2, B::FragmentStage, full_.get(), linear_.get()), B::sampledTexture(3, B::FragmentStage, map_.get(), nearest_.get()),
	                       B::sampledTexture(4, B::FragmentStage, signs_.get(), linear_.get())});
	return card::made(scene_b_);
}

bool City::sized(QSize s) {
	size_ = s;
	show_.reset(); up_.reset(); down_.reset(); scene_.reset(); show_b_.reset();
	levels_.clear();
	sharp_rt_.reset(); hdr_rp_.reset();
	sharp_.reset(rhi_->newTexture(QRhiTexture::RGBA16F, s, 1, QRhiTexture::RenderTarget));
	if (!card::made(sharp_)) return false;
	sharp_rt_.reset(rhi_->newTextureRenderTarget({QRhiColorAttachment(sharp_.get())}));
	if (!card::passes(sharp_rt_, hdr_rp_)) return false;
	QSize at = s;
	for (int i = 0; i < 6 && at.width() > 16 && at.height() > 16; ++i) {
		at = QSize(std::max(1, at.width() / 2), std::max(1, at.height() / 2));
		Level& l = levels_.emplace_back();
		l.tex.reset(rhi_->newTexture(QRhiTexture::RGBA16F, at, 1, QRhiTexture::RenderTarget));
		if (!card::made(l.tex)) return false;
		l.rt.reset(rhi_->newTextureRenderTarget({QRhiColorAttachment(l.tex.get())}));
		l.rt->setRenderPassDescriptor(hdr_rp_.get());
		if (!card::made(l.rt)) return false;
		for (auto* u : {&l.down_u, &l.up_u}) {
			u->reset(rhi_->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, sizeof(FullU)));
			if (!card::made(*u)) return false;
		}
	}
	const auto bind = [&](std::unique_ptr<QRhiShaderResourceBindings>& b, QRhiBuffer* u, QRhiTexture* t) {
		b.reset(rhi_->newShaderResourceBindings());
		b->setBindings({B::uniformBuffer(0, B::VertexStage | B::FragmentStage, u), B::sampledTexture(1, B::FragmentStage, t, linear_.get())});
		return card::made(b);
	};
	for (size_t i = 0; i < levels_.size(); ++i) {
		if (!bind(levels_[i].down, levels_[i].down_u.get(), i ? levels_[i - 1].tex.get() : sharp_.get())) return false;
		if (i + 1 < levels_.size() && !bind(levels_[i].up, levels_[i].up_u.get(), levels_[i + 1].tex.get())) return false;
	}
	show_b_.reset(rhi_->newShaderResourceBindings());
	show_b_->setBindings({B::uniformBuffer(0, B::VertexStage | B::FragmentStage, scene_u_.get()), B::sampledTexture(1, B::FragmentStage, sharp_.get(), linear_.get()),
	                      B::sampledTexture(2, B::FragmentStage, levels_[0].tex.get(), linear_.get()), B::sampledTexture(3, B::FragmentStage, dark_.get(), linear_.get()),
	                      B::sampledTexture(4, B::FragmentStage, map_.get(), linear_.get())});
	if (!card::made(show_b_)) return false;
	const auto pipe = [&](std::unique_ptr<QRhiGraphicsPipeline>& p, const char* vert, const char* frag, QRhiShaderResourceBindings* b, QRhiRenderPassDescriptor* rp) {
		p.reset(rhi_->newGraphicsPipeline());
		p->setShaderStages({{QRhiShaderStage::Vertex, shader(vert)}, {QRhiShaderStage::Fragment, shader(frag)}});
		p->setShaderResourceBindings(b);
		p->setVertexInputLayout({});
		p->setRenderPassDescriptor(rp);
		p->setTargetBlends({{}});
		return card::made(p);
	};
	return (place_ == city::Stage ? pipe(scene_, "city.vert", "stage.frag", scene_b_.get(), hdr_rp_.get()) : pipe(scene_, "city.vert", "city.frag", scene_b_.get(), hdr_rp_.get())) &&
	       pipe(down_, "full.vert", "down.frag", levels_[0].down.get(), hdr_rp_.get()) && pipe(up_, "full.vert", "up.frag", levels_[0].up.get(), hdr_rp_.get()) &&
	       (place_ == city::Stage ? pipe(show_, "city.vert", "stageshow.frag", show_b_.get(), target_rp_) : pipe(show_, "city.vert", "cityshow.frag", show_b_.get(), target_rp_));
}

void City::draw(QRhiCommandBuffer* cb, QRhiRenderTarget* target, const CityLight& light) {
	const QSize s = target->pixelSize();
	if (works_ && s != size_ && s.width() >= 64 && s.height() >= 64 && !sized(s)) {
		release();
		works_ = false;
	}
	if (!works_ || s != size_) {
		cb->beginPass(target, QColor(19, 19, 22), {1.0f, 0});
		cb->endPass();
		return;
	}
	QRhiResourceUpdateBatch* up = rhi_->nextResourceUpdateBatch();
	if (fresh_) {
		fresh_ = false;
		if (place_ == city::Stage) {              // (it needs no pictures)
			QImage none(4, 4, QImage::Format_RGBA8888);
			none.fill(Qt::black);
			for (auto* t : {&dark_, &full_, &signs_}) up->uploadTexture(t->get(), none);
			up->uploadTexture(map_.get(), none.copy(0, 0, 2, 2));
		} else {
			up->uploadTexture(dark_.get(), city::dark(place_));
			up->uploadTexture(full_.get(), city::full(place_));
			up->uploadTexture(map_.get(), city::map(place_));
			up->uploadTexture(signs_.get(), city::signs(place_));
		}
	}
	const float fl = rhi_->isYUpInFramebuffer() ? 0.0f : 1.0f;
	const float v = rhi_->isYUpInNDC() ? fl : 0.0f;
	SceneU u{};
	u.size[0] = (float)s.width(), u.size[1] = (float)s.height(), u.size[2] = rhi_->isYUpInFramebuffer() ? 1.0f : 0.0f, u.size[3] = rhi_->isYUpInNDC() ? 1.0f : 0.0f;
	u.level[0] = light.loud, u.level[1] = light.bass, u.level[2] = light.time, u.level[3] = float(place_);
	u.sides[0] = light.sides[0], u.sides[1] = light.sides[1];
	// How loud each side is at this moment.
	const auto mean = [](const auto& v, int from) {
		float sum = 0;
		for (int i = from; i < CityLight::kColumns; ++i) sum += v[size_t(i)] * v[size_t(i)];
		return std::sqrt(sum / float(CityLight::kColumns - from));
	};
	u.sides[2] = mean(light.left, 0), u.sides[3] = mean(light.right, 0);
	u.more[0] = light.rain, u.more[1] = light.fallen;
	u.more[2] = float(1 / std::log(light.top / 20)), u.more[3] = float(light.top);
	u.rise[0] = light.rise[0], u.rise[1] = light.rise[1];
	for (int side = 0; side < 2; ++side) std::copy(light.trail[side].begin(), light.trail[side].end(), u.trail[side]);
	for (int side = 0; side < 2; ++side) std::copy(light.last[side].begin(), light.last[side].end(), u.last[side]);
	for (int side = 0; side < 2; ++side) std::copy(light.keys[side].begin(), light.keys[side].end(), u.keys[side]);
	std::copy_n(light.quick, 3, u.quick);
	for (size_t i = 0; i < light.stage.size(); ++i) std::copy_n(light.stage[i].data(), 2, u.stage[i]);
	std::copy(light.width.begin(), light.width.end(), u.width);
	std::copy(light.plot.begin(), light.plot.end(), u.plot);
	// (Each step up of the glow leaves seven tenths of it.)
	if (place_ == city::Stage) u.rise[2] = float(std::pow(0.7, 1 - double(levels_.size())));
	std::copy(light.left.begin(), light.left.end(), u.left);
	std::copy(light.right.begin(), light.right.end(), u.right);
	up->updateDynamicBuffer(scene_u_.get(), 0, sizeof u, &u);
	for (size_t i = 0; i < levels_.size(); ++i) {
		const QSize f = i ? levels_[i - 1].tex->pixelSize() : s;
		const FullU d{{1.0f / f.width(), 1.0f / f.height(), 0, 0}, {v, 0, 0, 0}};
		up->updateDynamicBuffer(levels_[i].down_u.get(), 0, sizeof d, &d);
		if (i + 1 < levels_.size()) {
			const QSize g = levels_[i + 1].tex->pixelSize();
			const FullU e{{1.0f / g.width(), 1.0f / g.height(), 0.7f, 0}, {v, 0, 0, 0}};
			up->updateDynamicBuffer(levels_[i].up_u.get(), 0, sizeof e, &e);
		}
	}
	const auto pass = [&](QRhiRenderTarget* rt, QRhiGraphicsPipeline* p, QRhiShaderResourceBindings* b, QRhiResourceUpdateBatch* updates) {
		cb->beginPass(rt, Qt::black, {1.0f, 0}, updates);
		cb->setGraphicsPipeline(p);
		const QSize z = rt->pixelSize();
		cb->setViewport({0, 0, (float)z.width(), (float)z.height()});
		cb->setShaderResources(b);
		cb->draw(3);
		cb->endPass();
	};
	pass(sharp_rt_.get(), scene_.get(), scene_b_.get(), up);
	// The halo is what is left of the light at the coarsest step, brought up again a step at a time.
	for (Level& l : levels_) pass(l.rt.get(), down_.get(), l.down.get(), nullptr);
	for (size_t i = levels_.size() - 1; i-- > 0;) pass(levels_[i].rt.get(), up_.get(), levels_[i].up.get(), nullptr);
	pass(target, show_.get(), show_b_.get(), nullptr);
}
