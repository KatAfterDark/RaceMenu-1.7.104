#pragma once

// Live-built NPC heads (no usable baked facegen, e.g. NPCs moved to another race) get no face tint texture from
// the engine, which renders as a dark face. This composites the NPC's own tint layers onto her race's tint masks
// (the same data the Creation Kit bakes into FaceTint DDS files) and assigns the result to her face material.
// Toggle: skee64.ini [FaceGen] bTintLiveNPCHeads.
class NPCHeadTints : public RE::BSTEventSink<RE::TESObjectLoadedEvent>
{
public:
	static NPCHeadTints& GetSingleton();

	RE::BSEventNotifyControl ProcessEvent(const RE::TESObjectLoadedEvent* a_event, RE::BSTEventSource<RE::TESObjectLoadedEvent>* a_source) override;

	// Tints the actor's live-built head if it has no tint yet. Must run on the game thread.
	void Apply(RE::Actor* a_actor);

	// Schedules Apply for the next game-thread task pass. Called on TESObjectLoadedEvent and from the UpdateHeadState
	// hooks: the load event doesn't fire for every actor (2026-11-18: leveled Riften guards never got one), the head
	// update does. Apply is idempotent (skips heads that already carry our tint).
	static void Queue(RE::FormID a_actorID);

	// Loads Data\SKSE\Plugins\UBENPCs\tints.json (written by the UBE NPCs Synthesis patcher). The engine discards NPC
	// tint layers after loading the record, so this is where live-head tints get their layers from.
	void LoadData();

	struct Layer
	{
		std::uint16_t index;
		std::uint8_t  r, g, b;
		float         strength;
	};

private:
	std::unordered_map<RE::FormID, std::vector<Layer>> m_layers;
	// Races of the NPCs in tints.json (= the UBE races), so diagnostics can recognise our women by race even
	// when the record lookup fails. UBE races display as plain "Nord" etc.
	std::unordered_set<RE::TESRace*> m_races;
};

extern bool g_tintLiveNPCHeads;
