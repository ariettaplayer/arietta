// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Everything made on a graphics card can fail (no room, a window too large, a card that is gone), and what is built on
// something that failed brings the driver down. So each is asked for here, and the first that fails is the last.
#include <rhi/qrhi.h>

#include <memory>

namespace card {
inline int fails_at = 0;                  // the tests': the so-manieth from now on fails (0: none does by itself)
inline bool spoilt() { return fails_at > 0 && --fails_at == 0; }
template <typename T> bool made(const std::unique_ptr<T>& one) { return one && one->create() && !spoilt(); }
// The passes a target is drawn in: made by it, or not at all.
inline bool passes(const std::unique_ptr<QRhiTextureRenderTarget>& target, std::unique_ptr<QRhiRenderPassDescriptor>& pass) {
	pass.reset(target->newCompatibleRenderPassDescriptor());
	if (!pass || spoilt()) return false;
	target->setRenderPassDescriptor(pass.get());
	return made(target);
}
}  // namespace card
