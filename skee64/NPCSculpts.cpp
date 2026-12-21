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

bool NPCSculpts::ParseSculpt(const char* a_data, std::size_t a_size, const std::string& a_name, NPCSculpt& a_out)
{
	Reader        in(a_data, a_size);
	char          magic[4]{};
	std::uint32_t version = 0, divisor = 0, hostCount = 0;
	if (!in.Bytes(magic, 4) || std::memcmp(magic, "UBSC", 4) != 0 || !in.Read(version) || version != kVersion ||
		!in.Read(divisor) || divisor == 0 || !in.Read(hostCount)) {
		SKSE::log::error("{} - {}: bad header", __FUNCTION__, a_name);
		return false;
	}

	const float scale = 1.0f / static_cast<float>(divisor);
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

		HostDeltas deltas;
		deltas.reserve(count);
		for (std::uint32_t i = 0; i < count; ++i) {
			std::uint16_t vertex = 0;
			std::int16_t  d[3]{};
			if (!in.Read(vertex) || !in.Bytes(reinterpret_cast<char*>(d), sizeof(d))) {
				SKSE::log::error("{} - {}: truncated", __FUNCTION__, a_name);
				return false;
			}
			deltas.emplace_back(vertex, RE::NiPoint3(d[0] * scale, d[1] * scale, d[2] * scale));
		}
		a_out.emplace_back(std::move(host), std::move(deltas));
	}
	return true;
}

bool NPCSculpts::Add(RE::TESDataHandler* a_dataHandler, const std::string& a_plugin, RE::FormID a_localID, NPCSculpt&& a_sculpt)
{
	auto* npc = a_dataHandler->LookupForm<RE::TESNPC>(a_localID, a_plugin);
	if (!npc)
		return false;

	m_sculpts[npc] = std::move(a_sculpt);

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

		NPCSculpt sculpt;
		if (!ParseSculpt(sculptBytes.data(), sculptBytes.size(), std::format("{}\\{:08X}.sculpt", plugin, localID), sculpt)) {
			++failed;
			continue;
		}
		if (!Add(a_dataHandler, plugin, localID, std::move(sculpt)))
			++missing;
	}
	if (in.peek() != std::ifstream::traits_type::eof())
		SKSE::log::warn("{} - {}: unexpected data after the last entry", __FUNCTION__, kPack);

	SKSE::log::info("{} - loaded conformed faces for {} NPCs from {} ({} entries, {} for inactive plugins, {} without a matching NPC, {} unreadable)",
		__FUNCTION__, m_sculpts.size(), kPack, entryCount, inactive, missing, failed);
	return true;
}

void NPCSculpts::LoadData()
{
	m_sculpts.clear();

	auto* dataHandler = RE::TESDataHandler::GetSingleton();
	if (!LoadPack(dataHandler))
		LoadFolder(dataHandler);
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
			NPCSculpt  sculpt;
			if (!bytes || !ParseSculpt(bytes->data(), bytes->size(), entry.path().string(), sculpt)) {
				++failed;
				continue;
			}
			Add(dataHandler, plugin, localID, std::move(sculpt));
		}
	}

	SKSE::log::info("{} - loaded conformed faces for {} NPCs from the per-NPC files ({} files without a matching NPC, {} unreadable)",
		__FUNCTION__, m_sculpts.size(), missing, failed);
}

void NPCSculpts::Register()
{
	for (const auto& [npc, sculpt] : m_sculpts) {
		if (g_morphInterface.GetSculptTarget(npc, false))
			continue;  // something else (a preset) already sculpts her

		auto data = std::make_shared<SculptData>();
		for (const auto& [host, deltas] : sculpt) {
			auto hostData = data->GetSculptHost(SKEEFixedString(host), true);
			for (const auto& delta : deltas)
				hostData->force_insert(delta);
		}
		g_morphInterface.SetSculptTarget(npc, data);
	}
}

std::shared_ptr<SculptData> NPCSculpts::TemplateSculpt(RE::TESNPC* a_npc)
{
	if (!g_loadNPCSculpts || !a_npc || (a_npc->formID >> 24) != 0xFF)
		return nullptr;

	auto sculptOf = [a_npc](RE::TESNPC* a_other) -> SculptDataPtr {
		return a_other && a_other != a_npc ? g_morphInterface.GetSculptTarget(a_other, false) : nullptr;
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
	return nullptr;
}
