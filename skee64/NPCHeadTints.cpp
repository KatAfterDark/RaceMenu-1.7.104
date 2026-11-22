#include "NPCHeadTints.h"

#include "CDXD3DDevice.h"
#include "CDXNifPixelShaderCache.h"
#include "CDXNifTextureRenderer.h"
#include "SKEEHooks.h"
#include "FaceMorphInterface.h"
#include "NPCSculpts.h"

#include "RE/B/BSLightingShaderMaterialFacegen.h"
#include "RE/B/BSVisit.h"

#include <fstream>
#include <json/json.h>

extern CDXNifPixelShaderCache        g_pixelShaders;
extern const SKSE::TaskInterface*    g_task;
extern FaceMorphInterface            g_morphInterface;

bool g_tintLiveNPCHeads = true;

namespace
{
	// Plain white mask; the composite starts from it and the SkinTone layer paints her skin colour over all of it.
	constexpr const char* kBaseTexture = "textures\\actors\\character\\character assets\\tintmasks\\skintone.dds";

	std::string TexturePath(const char* a_path)
	{
		std::string path = a_path ? a_path : "";
		if (path.empty())
			return path;
		if (_strnicmp(path.c_str(), "textures\\", 9) != 0)
			path = "textures\\" + path;
		return path;
	}

	struct FaceMaterial
	{
		RE::BSGeometry*                         geometry = nullptr;
		RE::BSLightingShaderProperty*           shader = nullptr;
		RE::BSLightingShaderMaterialFacegen*    material = nullptr;
	};

	FaceMaterial FindFaceMaterial(RE::NiAVObject* a_faceNode)
	{
		FaceMaterial found;
		RE::BSVisit::TraverseScenegraphGeometries(a_faceNode, [&](RE::BSGeometry* a_geometry) {
			auto* shader = netimmerse_cast<RE::BSLightingShaderProperty*>(a_geometry->GetGeometryRuntimeData().shaderProperty.get());
			auto* material = shader ? static_cast<RE::BSLightingShaderMaterialBase*>(shader->material) : nullptr;
			if (material && material->GetFeature() == RE::BSShaderMaterial::Feature::kFaceGen) {
				found = { a_geometry, shader, static_cast<RE::BSLightingShaderMaterialFacegen*>(material) };
				return RE::BSVisit::BSVisitControl::kStop;
			}
			return RE::BSVisit::BSVisitControl::kContinue;
		});
		return found;
	}

	// Her tint layers as renderer masks, keyed so SkinTone paints first and the rest follow in record order.
	// Many NPCs (even vanilla ones) have no SkinTone layer: the Creation Kit then bakes the face's skin colour from
	// the record's QNAM (bodyTintColor), the same colour the body uses. Without that fallback the head stays on the
	// white base texture and doesn't match the body: a visible neck seam (2026-11-17, 322 of 1235 women).
	std::map<std::int32_t, CDXNifTextureRenderer::MaskData> BuildMasks(RE::TESNPC* a_npc, bool a_female, const std::vector<NPCHeadTints::Layer>& a_layers)
	{
		std::map<std::int32_t, CDXNifTextureRenderer::MaskData> masks;
		auto* race = a_npc ? a_npc->race : nullptr;
		auto* faceData = race ? race->faceRelatedData[a_female ? RE::SEXES::kFemale : RE::SEXES::kMale] : nullptr;
		if (!faceData || !faceData->tintMasks)
			return masks;

		std::unordered_map<std::uint16_t, const RE::TESRace::FaceRelatedData::TintAsset*> byIndex;
		const RE::TESRace::FaceRelatedData::TintAsset* skinToneAsset = nullptr;
		for (auto* asset : *faceData->tintMasks) {
			if (!asset)
				continue;
			byIndex[asset->texture.index] = asset;
			if (!skinToneAsset && asset->texture.skinTone == RE::TESRace::FaceRelatedData::TintAsset::TintLayer::SkinTone::kSkinTone)
				skinToneAsset = asset;
		}

		std::int32_t order = 1;
		for (const auto& layer : a_layers) {
			auto it = byIndex.find(layer.index);
			if (it == byIndex.end())
				continue;   // index not on this race's list; the patcher drops these, but stay defensive

			const auto alpha = static_cast<std::uint32_t>(std::clamp(layer.strength, 0.0f, 1.0f) * 255.0f);
			CDXNifTextureRenderer::MaskData mask;
			mask.texture = TexturePath(it->second->texture.file.textureName.c_str());
			mask.color = (alpha << 24) | (std::uint32_t(layer.r) << 16) | (std::uint32_t(layer.g) << 8) | layer.b;

			const bool skinTone = it->second->texture.skinTone == RE::TESRace::FaceRelatedData::TintAsset::TintLayer::SkinTone::kSkinTone;
			masks[skinTone ? 0 : order++] = mask;
		}

		if (!masks.contains(0) && skinToneAsset) {
			const auto& c = a_npc->bodyTintColor;
			CDXNifTextureRenderer::MaskData mask;
			mask.texture = TexturePath(skinToneAsset->texture.file.textureName.c_str());
			mask.color = (0xFFu << 24) | (std::uint32_t(c.red) << 16) | (std::uint32_t(c.green) << 8) | c.blue;
			masks[0] = mask;
		}
		return masks;
	}
}

void NPCHeadTints::LoadData()
{
	m_layers.clear();
	constexpr const char* kPath = "Data\\SKSE\\Plugins\\UBENPCs\\tints.json";
	std::ifstream file(kPath);
	if (!file) {
		SKSE::log::info("{} - {} not found; live NPC heads will not be tinted", __FUNCTION__, kPath);
		return;
	}

	Json::Value root;
	Json::CharReaderBuilder builder;
	std::string errors;
	if (!Json::parseFromStream(builder, file, &root, &errors)) {
		SKSE::log::error("{} - failed to parse {}: {}", __FUNCTION__, kPath, errors);
		return;
	}

	auto* dataHandler = RE::TESDataHandler::GetSingleton();
	const auto& npcs = root["npcs"];
	std::size_t missing = 0;
	for (const auto& key : npcs.getMemberNames()) {
		// "Plugin.esm|02C926"
		const auto bar = key.rfind('|');
		if (bar == std::string::npos)
			continue;
		const auto formID = dataHandler->LookupFormID(std::stoul(key.substr(bar + 1), nullptr, 16), key.substr(0, bar));
		if (!formID) {
			++missing;
			continue;
		}

		auto& layers = m_layers[formID];
		for (const auto& entry : npcs[key]) {
			if (entry.size() < 5)
				continue;
			layers.push_back({ static_cast<std::uint16_t>(entry[0].asUInt()), static_cast<std::uint8_t>(entry[1].asUInt()),
				static_cast<std::uint8_t>(entry[2].asUInt()), static_cast<std::uint8_t>(entry[3].asUInt()), entry[4].asFloat() / 100.0f });
		}
	}
	m_races.clear();
	for (const auto& [formID, layerList] : m_layers) {
		if (auto* npc = RE::TESForm::LookupByID<RE::TESNPC>(formID); npc && npc->race)
			m_races.insert(npc->race);
	}
	SKSE::log::info("{} - loaded tint layers for {} NPCs ({} entries not in the load order), {} races", __FUNCTION__, m_layers.size(), missing,
		m_races.size());
}

NPCHeadTints& NPCHeadTints::GetSingleton()
{
	static NPCHeadTints instance;
	return instance;
}

RE::BSEventNotifyControl NPCHeadTints::ProcessEvent(const RE::TESObjectLoadedEvent* a_event, RE::BSTEventSource<RE::TESObjectLoadedEvent>*)
{
	if (a_event && a_event->loaded)
		Queue(a_event->formID);
	return RE::BSEventNotifyControl::kContinue;
}

void NPCHeadTints::Queue(RE::FormID a_actorID)
{
	if (g_tintLiveNPCHeads && g_task) {
		// The head is assembled after the load event / head update; run on the next game-thread task pass.
		g_task->AddTask([a_actorID] {
			if (auto* actor = RE::TESForm::LookupByID<RE::Actor>(a_actorID); actor && !actor->IsPlayerRef())
				NPCHeadTints::GetSingleton().Apply(actor);
		});
	}
}

void NPCHeadTints::Apply(RE::Actor* a_actor)
{
	auto* npc = a_actor->GetActorBase();
	if (!npc)
		return;
	// Leveled/generic actors run on a temporary base copied from a template NPC; walk back to the record the data is
	// keyed by: the actor base, its faceNPC chain, the root face NPC, the actor's template base, and the TPLT chain
	// (NPC links only; a leveled list ends that chain).
	std::vector<RE::TESNPC*> candidates;
	auto addCandidate = [&](RE::TESNPC* a_npc) {
		if (a_npc && std::find(candidates.begin(), candidates.end(), a_npc) == candidates.end())
			candidates.push_back(a_npc);
	};
	addCandidate(npc);
	for (auto* faceNpc = npc->faceNPC; faceNpc && candidates.size() < 16; faceNpc = faceNpc->faceNPC)
		addCandidate(faceNpc);
	addCandidate(npc->GetRootFaceNPC());
	addCandidate(a_actor->GetTemplateBase());
	for (auto* tplt = npc->baseTemplateForm; tplt && candidates.size() < 16;) {
		auto* next = tplt->As<RE::TESNPC>();
		if (!next)
			break;
		addCandidate(next);
		tplt = next->baseTemplateForm;
	}

	const std::vector<Layer>* layers = nullptr;
	RE::TESNPC*               layersFrom = nullptr;
	for (auto* candidate : candidates) {
		if (auto it = m_layers.find(candidate->formID); it != m_layers.end()) {
			layers = &it->second;
			layersFrom = candidate;
			break;
		}
	}


	// Diagnostics: logged once per NPC per session, for women we have tint data for (and, as before, for any race
	// whose display name says UBE). UBE races display as plain "Nord" etc., so the name test alone missed them.
	static std::unordered_set<RE::FormID> reported;
	const char* raceName = npc->race ? npc->race->GetName() : "";
	const bool ourRace = npc->race && m_races.contains(npc->race);
	const bool diagnose = (layers || ourRace || (raceName && std::strstr(raceName, "UBE"))) && reported.insert(npc->formID).second;

	auto* faceNode = a_actor->GetFaceNode();
	if (!faceNode) {
		if (diagnose) SKSE::log::info("{} - {:08X} {} [{}]: no face node", __FUNCTION__, npc->formID, npc->GetName(), raceName);
		return;
	}

	auto face = FindFaceMaterial(faceNode);
	if (!face.material) {
		if (diagnose) {
			SKSE::log::info("{} - {:08X} {} [{}]: no FaceGen material on the head; geometries:", __FUNCTION__, npc->formID, npc->GetName(), raceName);
			RE::BSVisit::TraverseScenegraphGeometries(faceNode, [&](RE::BSGeometry* g) {
				auto* shader = netimmerse_cast<RE::BSLightingShaderProperty*>(g->GetGeometryRuntimeData().shaderProperty.get());
				auto* material = shader ? static_cast<RE::BSLightingShaderMaterialBase*>(shader->material) : nullptr;
				SKSE::log::info("    {} : shader={} feature={}", g->name.c_str(), shader ? "lighting" : "other/none",
					material ? static_cast<int>(material->GetFeature()) : -1);
				return RE::BSVisit::BSVisitControl::kContinue;
			});
		}
		return;
	}
	// Live-built heads normally get an unnamed, never-filled placeholder tint (the dark face). A named tint is
	// either one of ours ("NPCTint [...]", from an earlier pass: done) or a baked FaceTint the engine attached.
	// Leveled actors get their template's baked vanilla FaceTint even on a live UBE head; it's painted for the
	// vanilla head's UV layout and renders as a dark face (2026-11-17, Riften guards). For women we have tint data
	// for, that baked tint is replaced; everyone else keeps whatever the engine gave them.
	if (face.material->tintTexture && !face.material->tintTexture->name.empty()) {
		const std::string_view tintName = face.material->tintTexture->name.c_str();
		if (tintName.starts_with("NPCTint ["))
			return;
		if (!layers) {
			if (diagnose && npc->IsFemale()) {
				std::string chain;
				for (auto* c : candidates)
					chain += std::format(" {:08X}{}{}", c->formID, c->GetFormEditorID() && *c->GetFormEditorID() ? std::string("(") + c->GetFormEditorID() + ")" : "",
						g_morphInterface.GetSculptTarget(c, false) ? "[sculpt]" : "");
				SKSE::log::info("{} - {:08X} {} [{}]: UBE-race head keeps baked tint '{}'; no tints.json entry for:{} (actor ref {:08X}, base template {:08X})",
					__FUNCTION__, npc->formID, npc->GetName(), raceName, tintName, chain, a_actor->formID,
					npc->baseTemplateForm ? npc->baseTemplateForm->formID : 0);
			}
			return;
		}
		static std::unordered_set<RE::FormID> replaced;
		if (replaced.insert(npc->formID).second)
			SKSE::log::info("{} - {:08X} {} [{}]: replacing baked tint '{}' (data from {:08X}{}; head base {} conformed face)", __FUNCTION__,
				npc->formID, npc->GetName(), raceName, tintName, layersFrom->formID,
				layersFrom->GetFormEditorID() && *layersFrom->GetFormEditorID() ? std::string(" ") + layersFrom->GetFormEditorID() : "",
				g_morphInterface.GetSculptTarget(npc, false) || NPCSculpts::TemplateSculpt(npc) ? "has a" : "has NO");
	}

	if (!layers) {
		// Any live head left without a tint renders dark: log it once per base, with every record we tried and
		// whether NPCSculpts registered a conformed face for it.
		static std::unordered_set<RE::FormID> untinted;
		if (untinted.insert(npc->formID).second) {
			std::string chain;
			for (auto* c : candidates)
				chain += std::format(" {:08X}{}{}", c->formID, c->GetFormEditorID() && *c->GetFormEditorID() ? std::string("(") + c->GetFormEditorID() + ")" : "",
					g_morphInterface.GetSculptTarget(c, false) ? "[sculpt]" : "");
			SKSE::log::info("{} - {:08X} {} [{}]: live head left untinted; no tints.json entry for:{}", __FUNCTION__, npc->formID,
				npc->GetName(), raceName, chain);
		}
		return;
	}

	auto masks = BuildMasks(npc, npc->IsFemale(), *layers);
	if (masks.empty()) {
		if (diagnose) SKSE::log::info("{} - {:08X} {} [{}]: none of her {} tint layers match the race's masks", __FUNCTION__, npc->formID, npc->GetName(), raceName, layers->size());
		return;
	}

	RE::NiPointer<RE::NiTexture> base;
	RE::BSShaderManager::GetTexture(kBaseTexture, 1, base, false);
	if (!base) {
		SKSE::log::error("{} - base texture {} not found", __FUNCTION__, kBaseTexture);
		return;
	}

	REX::W32::ComPtr<REX::W32::ID3D11DeviceContext> context(RE::BSGraphics::Renderer::GetSingleton()->GetRuntimeData().context);
	REX::W32::ComPtr<REX::W32::ID3D11Device> d3d;
	context->GetDevice(d3d.GetAddressOf());
	if (!d3d.Get())
		return;
	CDXD3DDevice device(d3d, context);

	CDXNifTextureRenderer renderer;
	if (!renderer.Init(&device, &g_pixelShaders))
		return;

	char name[64];
	_snprintf_s(name, sizeof(name), "NPCTint [%08X]", npc->formID);
	RE::NiPointer<RE::NiSourceTexture> output;
	if (!renderer.ApplyMasksToTexture(&device, RE::NiPointer<RE::NiSourceTexture>(static_cast<RE::NiSourceTexture*>(base.get())), masks, name, output) || !output)
		return;

	// Same swap RaceMenu uses for overlays: SetMaterial copies the material, so the temporary is destroyed after.
	auto* newMaterial = static_cast<RE::BSLightingShaderMaterialFacegen*>(face.material->Create());
	newMaterial->CopyMembers(face.material);
	newMaterial->tintTexture = output;
	face.shader->SetMaterial(newMaterial, true);
	SKEE::InitializeShader(face.shader, face.geometry);
	newMaterial->~BSLightingShaderMaterialFacegen();
	RE::free(newMaterial);

	SKSE::log::info("{} - tinted {:08X} {} ({} layers; base {} conformed face)", __FUNCTION__, npc->formID, npc->GetName(), masks.size(),
		g_morphInterface.GetSculptTarget(npc, false) || NPCSculpts::TemplateSculpt(npc) ? "has a" : "has NO");
}
