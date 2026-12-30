// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "light_scene.h"

#include "card_made.h"

#include <QFile>

#include <algorithm>

namespace {
QShader shader(const char* name) {
	QFile f(QStringLiteral(":/arietta/shaders/") + QLatin1String(name) + QStringLiteral(".qsb"));
	if (!f.open(QIODevice::ReadOnly)) return {};
	return QShader::fromSerialized(f.readAll());
}
struct LightU { float size[4], what[4], more[48]; };
struct FullU { float texel[4], flip[4]; };
using B = QRhiShaderResourceBinding;
using P = QRhiGraphicsPipeline;
}  // namespace

void LightScene::release() {
	show_.reset(); up_.reset(); down_.reset(); show_b_.reset();
	layers_.clear();
	levels_.clear();
	sharp_rt_.reset(); up_rp_.reset(); glow_rp_.reset(); sharp_rp_.reset(); depth_.reset(); sharp_.reset(); show_u_.reset();
	nearest_.reset(); linear_.reset(); numbers_.reset();
	rhi_ = nullptr; size_ = {};
}

void LightScene::init(QRhi* rhi, QRhiRenderPassDescriptor* target, const LightPlan& plan) {
	if (works_ && rhi_ == rhi && target_rp_ == target) return;
	release();
	rhi_ = rhi;
	target_rp_ = target;
	plan_ = plan;
	ever_ = rhi->isTextureFormatSupported(QRhiTexture::RGBA32F) && rhi->isTextureFormatSupported(QRhiTexture::RGBA16F, QRhiTexture::RenderTarget) &&
	        rhi->isFeatureSupported(QRhi::TexelFetch) && rhi->isFeatureSupported(QRhi::Instancing);
	works_ = ever_ && made_once();
	if (!works_) release();
}

bool LightScene::made_once() {
	numbers_.reset(rhi_->newTexture(QRhiTexture::RGBA32F, plan_.numbers));
	if (!card::made(numbers_)) return false;
	nearest_.reset(rhi_->newSampler(QRhiSampler::Nearest, QRhiSampler::Nearest, QRhiSampler::None, QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
	if (!card::made(nearest_)) return false;
	linear_.reset(rhi_->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None, QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
	if (!card::made(linear_)) return false;
	show_u_.reset(rhi_->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, sizeof(FullU)));
	if (!card::made(show_u_)) return false;
	for (size_t i = 0; i < plan_.layers.size(); ++i) {
		Layer& l = layers_.emplace_back();
		l.u.reset(rhi_->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, sizeof(LightU)));
		if (!card::made(l.u)) return false;
		l.b.reset(rhi_->newShaderResourceBindings());
		l.b->setBindings({B::uniformBuffer(0, B::VertexStage | B::FragmentStage, l.u.get()), B::sampledTexture(1, B::VertexStage | B::FragmentStage, numbers_.get(), nearest_.get())});
		if (!card::made(l.b)) return false;
	}
	return true;
}

bool LightScene::sized(QSize s) {
	size_ = s;
	show_.reset(); up_.reset(); down_.reset(); show_b_.reset();
	for (Layer& l : layers_) l.p.reset();
	levels_.clear();
	sharp_rt_.reset(); up_rp_.reset(); glow_rp_.reset(); sharp_rp_.reset();
	const bool deep = std::any_of(plan_.layers.begin(), plan_.layers.end(), [](const LightLayer& l) { return l.how == LightLayer::Stands; });
	sharp_.reset(rhi_->newTexture(QRhiTexture::RGBA16F, s, 1, QRhiTexture::RenderTarget));
	if (!card::made(sharp_)) return false;
	QRhiTextureRenderTargetDescription into{QRhiColorAttachment(sharp_.get())};
	if (deep) {
		depth_.reset(rhi_->newRenderBuffer(QRhiRenderBuffer::DepthStencil, s));
		if (!card::made(depth_)) return false;
		into.setDepthStencilBuffer(depth_.get());
	}
	sharp_rt_.reset(rhi_->newTextureRenderTarget(into));
	if (!card::passes(sharp_rt_, sharp_rp_)) return false;
	QSize at = s;
	for (int i = 0; i < 6 && at.width() > 16 && at.height() > 16; ++i) {
		at = QSize(std::max(1, at.width() / 2), std::max(1, at.height() / 2));
		Level& l = levels_.emplace_back();
		l.tex.reset(rhi_->newTexture(QRhiTexture::RGBA16F, at, 1, QRhiTexture::RenderTarget));
		if (!card::made(l.tex)) return false;
		// Drawn into twice: what is left of the light at this step, and then, on top of that, what the coarser ones have.
		l.rt.reset(rhi_->newTextureRenderTarget({QRhiColorAttachment(l.tex.get())}));
		l.up_rt.reset(rhi_->newTextureRenderTarget({QRhiColorAttachment(l.tex.get())}, QRhiTextureRenderTarget::PreserveColorContents));
		if (i == 0) {
			if (!card::passes(l.rt, glow_rp_) || !card::passes(l.up_rt, up_rp_)) return false;
		} else {
			l.rt->setRenderPassDescriptor(glow_rp_.get());
			l.up_rt->setRenderPassDescriptor(up_rp_.get());
			if (!card::made(l.rt) || !card::made(l.up_rt)) return false;
		}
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
	show_b_->setBindings({B::uniformBuffer(0, B::VertexStage | B::FragmentStage, show_u_.get()), B::sampledTexture(1, B::FragmentStage, sharp_.get(), linear_.get()),
	                      B::sampledTexture(2, B::FragmentStage, levels_[0].tex.get(), linear_.get())});
	if (!card::made(show_b_)) return false;
	const auto pipe = [&](std::unique_ptr<P>& p, const char* vert, const char* frag, QRhiShaderResourceBindings* b, QRhiRenderPassDescriptor* rp, LightLayer::How how) {
		p.reset(rhi_->newGraphicsPipeline());
		p->setShaderStages({{QRhiShaderStage::Vertex, shader(vert)}, {QRhiShaderStage::Fragment, shader(frag)}});
		p->setShaderResourceBindings(b);
		p->setVertexInputLayout({});
		p->setRenderPassDescriptor(rp);
		P::TargetBlend t;
		if (how == LightLayer::Adds || how == LightLayer::AddsInFront) {
			t.enable = true;
			t.srcColor = t.dstColor = t.srcAlpha = t.dstAlpha = P::One;
		}
		p->setTargetBlends({t});
		p->setDepthTest(how == LightLayer::Stands || how == LightLayer::AddsInFront);
		p->setDepthWrite(how == LightLayer::Stands);
		p->setDepthOp(P::LessOrEqual);
		return card::made(p);
	};
	for (size_t i = 0; i < layers_.size(); ++i)
		if (!pipe(layers_[i].p, plan_.layers[i].vert, plan_.layers[i].frag, layers_[i].b.get(), sharp_rp_.get(), plan_.layers[i].how)) return false;
	return pipe(down_, "full.vert", "down.frag", levels_[0].down.get(), glow_rp_.get(), LightLayer::Covers) && pipe(up_, "full.vert", "up.frag", levels_[0].up.get(), up_rp_.get(), LightLayer::Adds) &&
	       pipe(show_, "full.vert", "lightshow.frag", show_b_.get(), target_rp_, LightLayer::Covers);
}

void LightScene::draw(QRhiCommandBuffer* cb, QRhiRenderTarget* target, const LightFrame& frame) {
	const QSize s = target->pixelSize();
	// (Smaller than this there is nothing to see, nor room for the glow's steps.)
	if (works_ && s != size_ && s.width() >= 64 && s.height() >= 64 && !sized(s)) {
		release();
		works_ = false;
	}
	const QColor ground = plan_.clear ? QColor(0, 0, 0, 0) : QColor(19, 19, 22);
	const qsizetype all = qsizetype(plan_.numbers.width()) * plan_.numbers.height() * 4;
	if (!works_ || s != size_ || qsizetype(frame.numbers.size()) != all) {
		cb->beginPass(target, ground, {1.0f, 0});
		cb->endPass();
		return;
	}
	QRhiResourceUpdateBatch* up = rhi_->nextResourceUpdateBatch();
	up->uploadTexture(numbers_.get(), QRhiTextureUploadEntry(0, 0, QRhiTextureSubresourceUploadDescription(frame.numbers.data(), quint32(all * 4))));
	LightU u{{float(s.width()), float(s.height()), rhi_->isYUpInFramebuffer() ? 1.f : 0.f, rhi_->isYUpInNDC() ? 1.f : 0.f}, {}, {}};
	std::copy(frame.more.begin(), frame.more.end(), u.more);
	for (size_t i = 0; i < layers_.size(); ++i) {
		u.what[0] = float(i);
		up->updateDynamicBuffer(layers_[i].u.get(), 0, sizeof u, &u);
	}
	const float v = rhi_->isYUpInNDC() ? (rhi_->isYUpInFramebuffer() ? 0.f : 1.f) : 0.f;
	for (size_t i = 0; i < levels_.size(); ++i) {
		const QSize f = i ? levels_[i - 1].tex->pixelSize() : s;
		const FullU d{{1.0f / f.width(), 1.0f / f.height(), 0, 0}, {v, 0, 0, 0}};
		up->updateDynamicBuffer(levels_[i].down_u.get(), 0, sizeof d, &d);
		if (i + 1 < levels_.size()) {
			const QSize g = levels_[i + 1].tex->pixelSize();
			const FullU e{{1.0f / g.width(), 1.0f / g.height(), 0.75f, 0}, {v, 0, 0, 0}};
			up->updateDynamicBuffer(levels_[i].up_u.get(), 0, sizeof e, &e);
		}
	}
	const FullU w{{1.0f / s.width(), 1.0f / s.height(), frame.glow, frame.light}, {v, plan_.clear ? 1.f : 0.f, 0, 0}};
	up->updateDynamicBuffer(show_u_.get(), 0, sizeof w, &w);
	const auto begin = [&](QRhiRenderTarget* rt, const QColor& on, QRhiResourceUpdateBatch* updates) {
		cb->beginPass(rt, on, {1.0f, 0}, updates);
		const QSize z = rt->pixelSize();
		cb->setViewport({0, 0, float(z.width()), float(z.height())});
	};
	begin(sharp_rt_.get(), Qt::black, up);
	for (size_t i = 0; i < layers_.size() && i < frame.draws.size(); ++i) {
		const auto& d = frame.draws[i];
		if (d.vertices <= 0 || d.instances <= 0) continue;
		cb->setGraphicsPipeline(layers_[i].p.get());
		const QSize z = s;
		cb->setViewport({0, 0, float(z.width()), float(z.height())});
		cb->setShaderResources(layers_[i].b.get());
		cb->draw(quint32(d.vertices), quint32(d.instances));
	}
	cb->endPass();
	const auto pass = [&](QRhiRenderTarget* rt, QRhiGraphicsPipeline* p, QRhiShaderResourceBindings* b, const QColor& on) {
		cb->beginPass(rt, on, {1.0f, 0});
		cb->setGraphicsPipeline(p);
		const QSize z = rt->pixelSize();
		cb->setViewport({0, 0, float(z.width()), float(z.height())});
		cb->setShaderResources(b);
		cb->draw(3);
		cb->endPass();
	};
	for (Level& l : levels_) pass(l.rt.get(), down_.get(), l.down.get(), Qt::black);
	for (size_t i = levels_.size() - 1; i-- > 0;) pass(levels_[i].up_rt.get(), up_.get(), levels_[i].up.get(), Qt::black);
	pass(target, show_.get(), show_b_.get(), ground);
}
