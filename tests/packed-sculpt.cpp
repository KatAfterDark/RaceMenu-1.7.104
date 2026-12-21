// SPDX-License-Identifier: GPL-3.0-or-later
// Checks SKEE::PackedSculpt::Store against the storage it replaces for NPCSculpts: SculptData's per-host
// std::unordered_map filled with force_insert (drop near-zero offsets, last repeated vertex wins).
#include "PackedSculpt.h"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <map>
#include <random>
#include <stdexcept>
#include <string>

namespace
{
	struct P
	{
		float x, y, z;
	};

	// The old path: one map per host, keyed case-insensitively like SKEEFixedString.
	using OldHost = std::unordered_map<std::uint16_t, P>;
	using OldSculpt = std::map<std::string, OldHost>;

	OldSculpt OldBuild(const SKEE::PackedSculpt::Sculpt& a_sculpt)
	{
		OldSculpt   out;
		const float scale = 1.0f / static_cast<float>(a_sculpt.divisor);
		for (const auto& [host, deltas] : a_sculpt.hosts) {
			auto& map = out[SKEE::PackedSculpt::HostKey(host)];
			for (const auto& d : deltas) {
				P p{ d.d[0] * scale, d.d[1] * scale, d.d[2] * scale };
				if (std::abs(p.x) < 0.00001 && std::abs(p.y) < 0.00001 && std::abs(p.z) < 0.00001)
					continue;
				map[d.vertex] = p;
			}
		}
		return out;
	}

	void Check(bool a_ok, const char* a_what)
	{
		if (!a_ok)
			throw std::runtime_error(a_what);
	}

	void Compare(const SKEE::PackedSculpt::Store<int>& a_store, int a_key, const OldSculpt& a_old)
	{
		const auto* entry = a_store.Find(a_key);
		Check(entry != nullptr, "entry missing");
		for (const auto& [host, map] : a_old) {
			OldHost got;
			bool    sorted = true;
			int     last = -1;
			const bool found = a_store.ForEachDelta(*entry, host, [&](std::uint16_t v, float x, float y, float z) {
				Check(!got.count(v), "vertex repeated in a host");
				got[v] = { x, y, z };
				sorted = sorted && static_cast<int>(v) > last;
				last = v;
			});
			Check(found || map.empty(), "host not found");
			Check(sorted, "host not sorted by vertex");
			Check(got.size() == map.size(), "offset count differs");
			for (const auto& [v, p] : map) {
				auto it = got.find(v);
				Check(it != got.end(), "vertex missing");
				Check(it->second.x == p.x && it->second.y == p.y && it->second.z == p.z, "offset value differs");
			}
		}
	}
}

int main()
{
	try {
		using namespace SKEE::PackedSculpt;

		// Hand-written case: threshold, repeats (last wins, but a dropped repeat doesn't erase), case-insensitive hosts.
		Sculpt s;
		s.divisor = 10000;
		s.hosts.push_back({ "Meshes\\Head.tri", { { 5, { 1, 2, 3 } }, { 2, { 0, 0, 0 } }, { 5, { 7, 8, 9 } }, { 9, { 4, 0, 0 } } } });
		s.hosts.push_back({ "MESHES\\HEAD.TRI", { { 9, { 0, 0, 0 } }, { 1, { -3, 0, 1 } } } });
		s.hosts.push_back({ "meshes\\eyes.tri", { { 0, { 0, 0, 0 } } } });

		Store<int> store;
		Check(store.Insert(1, s) == 3, "kept count");
		Compare(store, 1, OldBuild(s));
		Check(!store.ForEachDelta(*store.Find(1), "meshes\\eyes.tri", [](auto...) {}), "all-zero host kept");
		Check(!store.ForEachDelta(*store.Find(1), "nope.tri", [](auto...) {}), "unknown host found");
		Check(store.Find(2) == nullptr, "unknown key found");

		std::size_t hosts = 0, offsets = 0;
		store.ForEachHost(*store.Find(1), [&](std::string_view) { ++hosts; }, [&](std::uint16_t, float, float, float) { ++offsets; });
		Check(hosts == 1 && offsets == 3, "ForEachHost");

		// Random sculpts, many keys in one store, one replaced.
		std::mt19937 rng(1234);
		std::map<int, OldSculpt> expected;
		for (int key = 0; key < 300; ++key) {
			Sculpt r;
			r.divisor = 1 + rng() % 20000;
			const int hostCount = 1 + rng() % 4;
			for (int h = 0; h < hostCount; ++h) {
				std::vector<Delta> deltas(rng() % 400);
				for (auto& d : deltas) {
					d.vertex = static_cast<std::uint16_t>(rng() % 600);
					for (auto& c : d.d)
						c = static_cast<std::int16_t>(rng() % 5 == 0 ? 0 : static_cast<int>(rng() % 65536) - 32768);
				}
				r.hosts.push_back({ (rng() % 2 ? "Host" : "host") + std::to_string(rng() % 6) + ".tri", std::move(deltas) });
			}
			store.Insert(key + 10, r);
			expected[key + 10] = OldBuild(r);
		}
		for (const auto& [key, old] : expected)
			Compare(store, key, old);

		store.ShrinkToFit();
		for (const auto& [key, old] : expected)
			Compare(store, key, old);
		Compare(store, 1, OldBuild(s));

		std::cout << "packed-sculpt: ok (" << store.Size() << " sculpts, " << store.DeltaCount() << " offsets, "
		          << store.Bytes() << " bytes)\n";
		return 0;
	} catch (const std::exception& e) {
		std::cerr << "packed-sculpt: FAILED: " << e.what() << "\n";
		return 1;
	}
}
