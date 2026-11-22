#include "NPCSculpts.h"

#include "FaceMorphInterface.h"
#include "StringTable.h"

#include <fstream>

extern FaceMorphInterface g_morphInterface;

bool g_loadNPCSculpts = true;

namespace
{
	constexpr const char*   kRoot = "Data\\SKSE\\Plugins\\UBENPCs\\Sculpts";
	constexpr std::uint32_t kVersion = 1;

	template <class T>
	bool Read(std::ifstream& a_file, T& a_value)
	{
		return static_cast<bool>(a_file.read(reinterpret_cast<char*>(&a_value), sizeof(T)));
	}
}

NPCSculpts& NPCSculpts::GetSingleton()
{
	static NPCSculpts instance;
	return instance;
}

bool NPCSculpts::LoadFile(const std::filesystem::path& a_path, NPCSculpt& a_out)
{
	std::ifstream file(a_path, std::ios::binary);
	char          magic[4]{};
	std::uint32_t version = 0, divisor = 0, hostCount = 0;
	if (!file.read(magic, 4) || std::memcmp(magic, "UBSC", 4) != 0 || !Read(file, version) || version != kVersion ||
		!Read(file, divisor) || divisor == 0 || !Read(file, hostCount)) {
		SKSE::log::error("{} - {}: bad header", __FUNCTION__, a_path.string());
		return false;
	}

	const float scale = 1.0f / static_cast<float>(divisor);
	for (std::uint32_t h = 0; h < hostCount; ++h) {
		std::uint16_t length = 0;
		std::uint32_t count = 0;
		std::string   host;
		if (!Read(file, length)) {
			SKSE::log::error("{} - {}: truncated", __FUNCTION__, a_path.string());
			return false;
		}
		host.resize(length);
		if (!file.read(host.data(), length) || !Read(file, count)) {
			SKSE::log::error("{} - {}: truncated", __FUNCTION__, a_path.string());
			return false;
		}

		HostDeltas deltas;
		deltas.reserve(count);
		for (std::uint32_t i = 0; i < count; ++i) {
			std::uint16_t vertex = 0;
			std::int16_t  d[3]{};
			if (!Read(file, vertex) || !file.read(reinterpret_cast<char*>(d), sizeof(d))) {
				SKSE::log::error("{} - {}: truncated", __FUNCTION__, a_path.string());
				return false;
			}
			deltas.emplace_back(vertex, RE::NiPoint3(d[0] * scale, d[1] * scale, d[2] * scale));
		}
		a_out.emplace_back(std::move(host), std::move(deltas));
	}
	return true;
}

void NPCSculpts::LoadData()
{
	m_sculpts.clear();

	std::error_code ec;
	if (!std::filesystem::is_directory(kRoot, ec)) {
		SKSE::log::info("{} - {} not found; no conformed NPC faces", __FUNCTION__, kRoot);
		return;
	}

	auto*       dataHandler = RE::TESDataHandler::GetSingleton();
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

			auto* npc = dataHandler->LookupForm<RE::TESNPC>(localID, plugin);
			if (!npc) {
				++missing;
				continue;
			}

			NPCSculpt sculpt;
			if (!LoadFile(entry.path(), sculpt)) {
				++failed;
				continue;
			}
			m_sculpts[npc] = std::move(sculpt);

			// The sculpt is her whole face; the engine would otherwise add her slider morphs on top of it.
			if (npc->faceData)
				std::fill(std::begin(npc->faceData->morphs), std::end(npc->faceData->morphs), 0.0f);
		}
	}

	SKSE::log::info("{} - loaded conformed faces for {} NPCs ({} files without a matching NPC, {} unreadable)", __FUNCTION__,
		m_sculpts.size(), missing, failed);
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
