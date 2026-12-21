#include "NPCSculpts.h"

#include "FaceMorphInterface.h"
#include "StringTable.h"

#include <format>
#include <fstream>
#include <optional>

extern FaceMorphInterface g_morphInterface;

bool g_loadNPCSculpts = true;

namespace
{
	constexpr const char*   kRoot = "Data\\SKSE\\Plugins\\UBENPCs\\Sculpts";
	constexpr const char*   kPack = "Data\\SKSE\\Plugins\\UBENPCs\\Sculpts.pack";
	constexpr std::uint32_t kVersion = 1;
	constexpr std::uint32_t kPackVersion = 1;

	static_assert(SKEE::PackedSculpt::kVertexThreshold == VERTEX_THRESHOLD);

	// Bounds-checked little-endian reader over a byte buffer.
	class Reader
	{
	public:
		Reader(const char* a_data, std::size_t a_size) :
			m_data(a_data), m_size(a_size) {}

		template <class T>
		bool Read(T& a_value)
		{
			return Bytes(reinterpret_cast<char*>(&a_value), sizeof(T));
		}

		bool Bytes(char* a_out, std::size_t a_count)
		{
			if (a_count > m_size - m_pos)
				return false;
			std::memcpy(a_out, m_data + m_pos, a_count);
			m_pos += a_count;
			return true;
		}

	private:
		const char* m_data;
		std::size_t m_size;
		std::size_t m_pos{ 0 };
	};

	// Whole file in one read (nullopt if it can't be opened or read).
	std::optional<std::vector<char>> ReadWholeFile(const std::filesystem::path& a_path)
	{
		std::ifstream file(a_path, std::ios::binary | std::ios::ate);
		if (!file)
			return std::nullopt;
		const auto size = static_cast<std::size_t>(file.tellg());
		std::vector<char> bytes(size);
		file.seekg(0);
		if (size && !file.read(bytes.data(), static_cast<std::streamsize>(size)))
			return std::nullopt;
		return bytes;
	}
}

NPCSculpts& NPCSculpts::GetSingleton()
{
	static NPCSculpts instance;
	return instance;
}

bool NPCSculpts::ParseSculpt(const char* a_data, std::size_t a_size, const std::string& a_name, Sculpt& a_out)
{
	Reader        in(a_data, a_size);
	char          magic[4]{};
	std::uint32_t version = 0, divisor = 0, hostCount = 0;
	if (!in.Bytes(magic, 4) || std::memcmp(magic, "UBSC", 4) != 0 || !in.Read(version) || version != kVersion ||
		!in.Read(divisor) || divisor == 0 || !in.Read(hostCount)) {
		SKSE::log::error("{} - {}: bad header", __FUNCTION__, a_name);
		return false;
	}

	a_out.divisor = divisor;
	a_out.hosts.reserve(hostCount);
	for (std::uint32_t h = 0; h < hostCount; ++h) {
		std::uint16_t length = 0;
		std::uint32_t count = 0;
		std::string   host;
		if (!in.Read(length)) {
			SKSE::log::error("{} - {}: truncated", __FUNCTION__, a_name);
			return false;
		}
		host.resize(length);
		if (!in.Bytes(host.data(), length) || !in.Read(count)) {
			SKSE::log::error("{} - {}: truncated", __FUNCTION__, a_name);
			return false;
		}

		// Same layout as SKEE::PackedSculpt::Delta (u16 vertex, i16 dx, dy, dz), so one copy per host.
		std::vector<SKEE::PackedSculpt::Delta> deltas(count);
		if (count && !in.Bytes(reinterpret_cast<char*>(deltas.data()), count * sizeof(SKEE::PackedSculpt::Delta))) {
			SKSE::log::error("{} - {}: truncated", __FUNCTION__, a_name);
			return false;
		}
		a_out.hosts.emplace_back(std::move(host), std::move(deltas));
	}
	return true;
}

bool NPCSculpts::Add(RE::TESDataHandler* a_dataHandler, const std::string& a_plugin, RE::FormID a_localID, const Sculpt& a_sculpt)
{
	auto* npc = a_dataHandler->LookupForm<RE::TESNPC>(a_localID, a_plugin);
	if (!npc)
		return false;

	m_store.Insert(npc, a_sculpt);

	// The sculpt is her whole face; the engine would otherwise add her slider morphs on top of it.
	if (npc->faceData)
		std::fill(std::begin(npc->faceData->morphs), std::end(npc->faceData->morphs), 0.0f);
	return true;
}

bool NPCSculpts::LoadPack(RE::TESDataHandler* a_dataHandler)
{
	std::error_code ec;
	if (!std::filesystem::is_regular_file(kPack, ec))
		return false;

	// Streamed (the pack is hundreds of MB): one open, a large read buffer, one sculpt in memory at a time.
	std::vector<char> streamBuffer(1 << 20);
	std::ifstream     in;
	in.rdbuf()->pubsetbuf(streamBuffer.data(), static_cast<std::streamsize>(streamBuffer.size()));
	in.open(kPack, std::ios::binary);
	if (!in) {
		SKSE::log::error("{} - {} could not be opened; falling back to the per-NPC files", __FUNCTION__, kPack);
		return false;
	}
	auto read = [&in](auto& a_value) { return static_cast<bool>(in.read(reinterpret_cast<char*>(&a_value), sizeof(a_value))); };

	// Every kept offset is one 8-byte record of the file, so its size bounds the store: one allocation instead of a
	// doubling vector (which would briefly hold up to three times the final size), trimmed after the last entry.
	if (const auto packSize = std::filesystem::file_size(kPack, ec); !ec)
		m_store.Reserve(static_cast<std::size_t>(packSize / sizeof(SKEE::PackedSculpt::Delta)));

	char          magic[4]{};
	std::uint32_t version = 0, entryCount = 0;
	if (!in.read(magic, 4) || std::memcmp(magic, "UBSP", 4) != 0 || !read(version) || version != kPackVersion ||
		!read(entryCount)) {
		SKSE::log::error("{} - {}: bad header; falling back to the per-NPC files", __FUNCTION__, kPack);
		return false;
	}

	// Active-plugin check once per plugin name instead of once per NPC.
	std::unordered_map<std::string, bool> pluginActive;
	auto isActive = [&](const std::string& a_plugin) {
		auto [it, inserted] = pluginActive.try_emplace(a_plugin, false);
		if (inserted)
			it->second = a_dataHandler->LookupLoadedModByName(a_plugin) || a_dataHandler->LookupLoadedLightModByName(a_plugin);
		return it->second;
	};

	std::vector<char> sculptBytes;
	std::size_t       missing = 0, failed = 0, inactive = 0;
	for (std::uint32_t e = 0; e < entryCount; ++e) {
		std::uint16_t pluginLength = 0;
		std::uint32_t localID = 0, size = 0;
		std::string   plugin;
		if (!read(pluginLength)) {
			SKSE::log::error("{} - {}: truncated at entry {}", __FUNCTION__, kPack, e);
			break;
		}
		plugin.resize(pluginLength);
		if (!in.read(plugin.data(), pluginLength) || !read(localID) || !read(size)) {
			SKSE::log::error("{} - {}: truncated at entry {}", __FUNCTION__, kPack, e);
			break;
		}
		if (!isActive(plugin)) {
			++inactive;  // plugin not active in this load order (light plugins are a separate list)
			in.seekg(size, std::ios::cur);
			continue;
		}
		sculptBytes.resize(size);
		if (size && !in.read(sculptBytes.data(), size)) {
			SKSE::log::error("{} - {}: truncated at entry {}", __FUNCTION__, kPack, e);
			break;
		}

		Sculpt sculpt;
		if (!ParseSculpt(sculptBytes.data(), sculptBytes.size(), std::format("{}\\{:08X}.sculpt", plugin, localID), sculpt)) {
			++failed;
			continue;
		}
		if (!Add(a_dataHandler, plugin, localID, sculpt))
			++missing;
	}
	if (in.peek() != std::ifstream::traits_type::eof())
		SKSE::log::warn("{} - {}: unexpected data after the last entry", __FUNCTION__, kPack);

	SKSE::log::info("{} - loaded conformed faces for {} NPCs from {} ({} entries, {} for inactive plugins, {} without a matching NPC, {} unreadable)",
		__FUNCTION__, m_store.Size(), kPack, entryCount, inactive, missing, failed);
	return true;
}

void NPCSculpts::LoadData()
{
	m_store.Clear();
	Revert();

	auto* dataHandler = RE::TESDataHandler::GetSingleton();
	if (!LoadPack(dataHandler)) {
		m_store.Clear();  // a pack that failed partway may have added some
		LoadFolder(dataHandler);
	}
	m_store.ShrinkToFit();

	SKSE::log::info("{} - {} conformed faces, {} vertex offsets, about {:.1f} MB kept for the session", __FUNCTION__,
		m_store.Size(), m_store.DeltaCount(), m_store.Bytes() / (1024.0 * 1024.0));
}

void NPCSculpts::LoadFolder(RE::TESDataHandler* a_dataHandler)
{
	std::error_code ec;
	if (!std::filesystem::is_directory(kRoot, ec)) {
		SKSE::log::info("{} - {} not found; no conformed NPC faces", __FUNCTION__, kRoot);
		return;
	}

	auto*       dataHandler = a_dataHandler;
	std::size_t missing = 0, failed = 0;
	for (const auto& pluginDir : std::filesystem::directory_iterator(kRoot, ec)) {
		if (!pluginDir.is_directory())
			continue;
		const auto plugin = pluginDir.path().filename().string();
		if (!dataHandler->LookupLoadedModByName(plugin) && !dataHandler->LookupLoadedLightModByName(plugin))
			continue;  // plugin not active in this load order (light plugins are a separate list)

		for (const auto& entry : std::filesystem::directory_iterator(pluginDir.path(), ec)) {
			if (!entry.is_regular_file() || entry.path().extension() != ".sculpt")
				continue;

			RE::FormID localID = 0;
			try {
				localID = static_cast<RE::FormID>(std::stoul(entry.path().stem().string(), nullptr, 16));
			} catch (const std::exception&) {
				++failed;
				continue;
			}

			if (!dataHandler->LookupForm<RE::TESNPC>(localID, plugin)) {
				++missing;
				continue;
			}

			const auto bytes = ReadWholeFile(entry.path());
			Sculpt     sculpt;
			if (!bytes || !ParseSculpt(bytes->data(), bytes->size(), entry.path().string(), sculpt)) {
				++failed;
				continue;
			}
			Add(dataHandler, plugin, localID, sculpt);
		}
	}

	SKSE::log::info("{} - loaded conformed faces for {} NPCs from the per-NPC files ({} files without a matching NPC, {} unreadable)",
		__FUNCTION__, m_store.Size(), missing, failed);
}

void NPCSculpts::Revert()
{
	std::lock_guard lock(m_suppressedLock);
	m_suppressed.clear();
}

void NPCSculpts::Suppress(RE::TESNPC* a_npc)
{
	if (!a_npc || !m_store.Find(a_npc))
		return;
	std::lock_guard lock(m_suppressedLock);
	m_suppressed.insert(a_npc);
}

bool NPCSculpts::HasConformed(RE::TESNPC* a_npc) const
{
	if (!g_loadNPCSculpts || !a_npc || !m_store.Find(a_npc))
		return false;
	std::lock_guard lock(m_suppressedLock);
	return !m_suppressed.contains(a_npc);
}

SculptDataPtr NPCSculpts::Expand(RE::TESNPC* a_npc) const
{
	if (!HasConformed(a_npc))
		return nullptr;

	// Same result the old per-revert registration built for every NPC: a host map per head part, filled with
	// force_insert (the store already dropped near-zero offsets and kept the last of repeated vertices).
	auto                data = std::make_shared<SculptData>();
	MappedSculptDataPtr hostData;
	m_store.ForEachHost(
		*m_store.Find(a_npc),
		[&](std::string_view a_host) { hostData = data->GetSculptHost(SKEEFixedString(std::string(a_host)), true); },
		[&](std::uint16_t a_vertex, float a_x, float a_y, float a_z) { hostData->force_insert({ a_vertex, RE::NiPoint3(a_x, a_y, a_z) }); });
	return data;
}

SculptSource NPCSculpts::Find(RE::TESNPC* a_npc)
{
	if (!a_npc)
		return {};
	if (auto stored = g_morphInterface.FindSculptTarget(a_npc))
		return { stored, nullptr };
	if (GetSingleton().HasConformed(a_npc))
		return { nullptr, a_npc };
	return {};
}

SculptSource NPCSculpts::ForHead(RE::TESNPC* a_npc)
{
	if (auto source = Find(a_npc))
		return source;
	return TemplateSculpt(a_npc);  // leveled actor: her template's face
}

SculptSource NPCSculpts::TemplateSculpt(RE::TESNPC* a_npc)
{
	if (!g_loadNPCSculpts || !a_npc || (a_npc->formID >> 24) != 0xFF)
		return {};

	auto sculptOf = [a_npc](RE::TESNPC* a_other) -> SculptSource {
		return a_other && a_other != a_npc ? Find(a_other) : SculptSource{};
	};
	int hops = 0;
	for (auto* face = a_npc->faceNPC; face && hops < 16; face = face->faceNPC, ++hops) {
		if (auto sculpt = sculptOf(face))
			return sculpt;
	}
	if (auto sculpt = sculptOf(a_npc->GetRootFaceNPC()))
		return sculpt;
	hops = 0;
	for (auto* tplt = a_npc->baseTemplateForm; tplt && hops < 16; ++hops) {
		auto* next = tplt->As<RE::TESNPC>();
		if (!next)
			break;
		if (auto sculpt = sculptOf(next))
			return sculpt;
		tplt = next->baseTemplateForm;
	}
	return {};
}
