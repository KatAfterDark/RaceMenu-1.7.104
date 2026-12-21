// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Compact, game-independent storage for many sculpts that are only ever read (NPCSculpts' conformed NPC faces).
//
// RaceMenu's own sculpt type (SculptData -> MappedSculptData) keeps one std::unordered_map node per changed vertex,
// about 60 to 80 bytes each once the node, its heap block and the bucket array are counted. That is fine for the
// player's face, but thousands of NPC faces stored that way came to several GB. This store keeps every offset the
// way the .sculpt file has it, 8 bytes per vertex, in one shared array:
//   deltas: { u16 vertex; i16 dx, dy, dz }, offset = d / divisor (the divisor is per sculpt)
//   hosts:  one span of deltas per head part (CharGen morph path), sorted by vertex
//   entries: one per key (NPC), pointing at its hosts
// Host names compare case-insensitively (ASCII), the same as SKEEFixedString does.
//
// Inserting does what SculptData's force_insert did, so reading a sculpt back gives the same offsets: an offset whose
// three components are all under kVertexThreshold is dropped, and when a vertex repeats within a host the last
// (kept) value wins.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace SKEE::PackedSculpt
{
	inline constexpr double kVertexThreshold = 0.00001;  // FaceMorphInterface.h VERTEX_THRESHOLD

	struct Delta
	{
		std::uint16_t vertex;
		std::int16_t  d[3];
	};
	static_assert(sizeof(Delta) == 8);

	// One sculpt as read from a file, before it goes into a Store.
	struct Sculpt
	{
		std::uint32_t                                           divisor{ 1 };
		std::vector<std::pair<std::string, std::vector<Delta>>> hosts;  // file order
	};

	inline std::string HostKey(std::string_view a_host)
	{
		std::string key(a_host);
		for (auto& c : key) {
			if (c >= 'A' && c <= 'Z')
				c = static_cast<char>(c - 'A' + 'a');
		}
		return key;
	}

	template <class Key>
	class Store
	{
	public:
		struct Host
		{
			std::uint32_t name;   // index into m_hostNames
			std::uint32_t first;  // index into m_deltas
			std::uint32_t count;
		};

		struct Entry
		{
			float         scale;  // 1 / divisor
			std::uint32_t firstHost;
			std::uint32_t hostCount;
		};

		void Clear()
		{
			m_entries.clear();
			m_hosts.clear();
			m_deltas.clear();
			m_hostNames.clear();
			m_hostIndex.clear();
		}

		void Reserve(std::size_t a_deltas) { m_deltas.reserve(a_deltas); }

		void ShrinkToFit()
		{
			m_deltas.shrink_to_fit();
			m_hosts.shrink_to_fit();
		}

		// Adds (or replaces) the sculpt of a_key. Returns the number of offsets kept.
		std::size_t Insert(const Key& a_key, const Sculpt& a_sculpt)
		{
			const float scale = 1.0f / static_cast<float>(a_sculpt.divisor ? a_sculpt.divisor : 1);

			struct Item
			{
				std::uint32_t name;
				Delta         delta;
			};
			std::vector<Item> items;
			std::size_t       total = 0;
			for (const auto& host : a_sculpt.hosts)
				total += host.second.size();
			items.reserve(total);

			for (const auto& [host, deltas] : a_sculpt.hosts) {
				const auto name = Intern(host);
				for (const auto& delta : deltas) {
					if (std::abs(delta.d[0] * scale) < kVertexThreshold && std::abs(delta.d[1] * scale) < kVertexThreshold &&
						std::abs(delta.d[2] * scale) < kVertexThreshold)
						continue;
					items.push_back({ name, delta });
				}
			}

			// Group by host and sort by vertex; stable, so of repeated vertices the last one read is the last in its run.
			std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
				return a.name != b.name ? a.name < b.name : a.delta.vertex < b.delta.vertex;
			});

			Entry       entry{ scale, static_cast<std::uint32_t>(m_hosts.size()), 0 };
			std::size_t kept = 0;
			for (std::size_t i = 0; i < items.size();) {
				const auto name = items[i].name;
				Host       host{ name, static_cast<std::uint32_t>(m_deltas.size()), 0 };
				for (; i < items.size() && items[i].name == name; ++i) {
					const bool lastOfVertex = i + 1 == items.size() || items[i + 1].name != name ||
					                          items[i + 1].delta.vertex != items[i].delta.vertex;
					if (lastOfVertex) {
						m_deltas.push_back(items[i].delta);
						++host.count;
						++kept;
					}
				}
				m_hosts.push_back(host);
				++entry.hostCount;
			}

			m_entries[a_key] = entry;  // a replaced entry's old spans stay unused in the arrays (duplicates are rare)
			return kept;
		}

		const Entry* Find(const Key& a_key) const
		{
			auto it = m_entries.find(a_key);
			return it != m_entries.end() ? &it->second : nullptr;
		}

		// Calls a_func(vertex, x, y, z) for each offset of a_entry on the head part whose sculpt host is a_host.
		// Returns false if this sculpt doesn't touch that host.
		template <class F>
		bool ForEachDelta(const Entry& a_entry, std::string_view a_host, F&& a_func) const
		{
			auto name = m_hostIndex.find(HostKey(a_host));
			if (name == m_hostIndex.end())
				return false;
			for (std::uint32_t h = 0; h < a_entry.hostCount; ++h) {
				const auto& host = m_hosts[a_entry.firstHost + h];
				if (host.name != name->second)
					continue;
				Visit(a_entry, host, a_func);
				return true;
			}
			return false;
		}

		// Calls a_onHost(hostName) once per host of a_entry, then a_onDelta(vertex, x, y, z) for each of its offsets.
		template <class FHost, class FDelta>
		void ForEachHost(const Entry& a_entry, FHost&& a_onHost, FDelta&& a_onDelta) const
		{
			for (std::uint32_t h = 0; h < a_entry.hostCount; ++h) {
				const auto& host = m_hosts[a_entry.firstHost + h];
				a_onHost(std::string_view(m_hostNames[host.name]));
				Visit(a_entry, host, a_onDelta);
			}
		}

		std::size_t Size() const { return m_entries.size(); }
		std::size_t DeltaCount() const { return m_deltas.size(); }

		// Rough heap use, for the log.
		std::size_t Bytes() const
		{
			std::size_t bytes = m_deltas.capacity() * sizeof(Delta) + m_hosts.capacity() * sizeof(Host) +
			                    m_entries.size() * (sizeof(Key) + sizeof(Entry) + 4 * sizeof(void*));
			for (const auto& name : m_hostNames)
				bytes += sizeof(std::string) + name.capacity() * 2;
			return bytes;
		}

	private:
		template <class F>
		void Visit(const Entry& a_entry, const Host& a_host, F& a_func) const
		{
			const Delta* delta = m_deltas.data() + a_host.first;
			for (std::uint32_t i = 0; i < a_host.count; ++i, ++delta)
				a_func(delta->vertex, delta->d[0] * a_entry.scale, delta->d[1] * a_entry.scale, delta->d[2] * a_entry.scale);
		}

		std::uint32_t Intern(const std::string& a_host)
		{
			auto [it, inserted] = m_hostIndex.try_emplace(HostKey(a_host), static_cast<std::uint32_t>(m_hostNames.size()));
			if (inserted)
				m_hostNames.push_back(a_host);  // first spelling seen
			return it->second;
		}

		std::unordered_map<Key, Entry>                 m_entries;
		std::vector<Host>                              m_hosts;
		std::vector<Delta>                             m_deltas;
		std::vector<std::string>                       m_hostNames;
		std::unordered_map<std::string, std::uint32_t> m_hostIndex;  // HostKey -> index
	};
}
