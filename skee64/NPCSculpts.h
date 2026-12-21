#pragma once

// Per-NPC sculpt files for live-built NPC heads.
//
// NPCs moved to a UBE race get their heads built live, which ignores baked FaceGen. A data mod can ship each
// NPC's face as RaceMenu sculpt deltas, one file per NPC:
//   Data\SKSE\Plugins\UBENPCs\Sculpts\<Plugin>\<local FormID, 8 hex>.sculpt
// The sculpt is the NPC's complete face, so her NAM9 face slider values are zeroed in memory to keep the engine from
// adding them a second time. NPCs without a file are untouched.
//
// Memory: the faces are read once at data load into a compact store (PackedSculpt.h, 8 bytes per changed vertex, the
// same as on disk) and stay there for the whole game session. A save load doesn't touch them. Nothing is expanded per
// NPC: when a head is built, FaceMorphInterface::ApplyMorph/s add her offsets straight from the store (SculptSource),
// so only heads being built read the data and no per-NPC copy is kept for anyone who isn't on screen. Precedence is
// as before: a sculpt in RaceMenu's own storage (the player's save data, an applied preset, RaceMenu sculpting) beats
// the conformed face, and erasing an NPC's sculpt (a preset without one, the console command) hides her conformed face
// until the next save load. Anything that asks the sculpt storage for her sculpt (SculptStorage::GetSculptTarget:
// RaceMenu's sculpt tools, preset export) gets a regular editable copy expanded into the storage, which the next
// revert drops. NPC sculpts are never written to the co-save (FaceMorphInterface::Save only stores the player's).
//
// File layout (little endian):
//   char magic[4] = "UBSC"; u32 version = 1; u32 divisor; u32 hostCount;
//   hostCount x { u16 length; char host[length]; u32 count; count x { u16 vertex; i16 dx, dy, dz } }
// host = the head part's CharGen morph path (SculptData::GetHostByPart); delta = d / divisor.
//
// Pack (preferred when present): Data\SKSE\Plugins\UBENPCs\Sculpts.pack holds all of those files in one, so data
// load opens one file instead of thousands (each open is slow through a virtual file system):
//   char magic[4] = "UBSP"; u32 version = 1; u32 entryCount;
//   entryCount x { u16 pluginLength; char plugin[pluginLength]; u32 localFormID; u32 size; u8 sculptFile[size] }
// sculptFile = the .sculpt file above, byte for byte. Without a pack the per-NPC files are read as before.
//
// Toggle: skee64.ini [FaceGen] bLoadNPCSculpts (default on).
#include "FaceMorphInterface.h"
#include "PackedSculpt.h"

#include <mutex>
#include <unordered_set>

// The sculpt a head is built with: one in RaceMenu's sculpt storage, or a conformed face from the pack.
struct SculptSource
{
	SculptDataPtr stored;
	RE::TESNPC*   conformed{ nullptr };  // NPC whose conformed face to read (her template, for a leveled actor)

	explicit operator bool() const { return stored || conformed; }

	// Calls a_func(vertex, const RE::NiPoint3& offset) for each offset on the head part whose sculpt host is a_host.
	template <class F>
	void ForEachOffset(const SKEEFixedString& a_host, F&& a_func) const;
};

class NPCSculpts
{
public:
	static NPCSculpts& GetSingleton();

	// Reads every sculpt file once at data load and zeroes the face sliders of the NPCs that have one.
	void LoadData();

	// Save-load / new-game reset (SKEE64Serialization_Revert): conformed faces erased since the last load apply again,
	// as they did when the faces were re-registered after every revert. The faces themselves stay loaded.
	void Revert();

	// The NPC's sculpt was erased from RaceMenu's storage: stop applying her conformed face until the next revert.
	void Suppress(RE::TESNPC* a_npc);

	// Her conformed face, if she has one that applies now (loaded and not erased).
	bool HasConformed(RE::TESNPC* a_npc) const;

	// Her conformed face as a regular SculptData (nullptr if none applies), for SculptStorage::GetSculptTarget.
	SculptDataPtr Expand(RE::TESNPC* a_npc) const;

	// The sculpt of this NPC itself: RaceMenu's storage first, then her conformed face. Expands nothing.
	static SculptSource Find(RE::TESNPC* a_npc);

	// The sculpt her live head is built with: Find(a_npc), or for a leveled actor TemplateSculpt(a_npc).
	static SculptSource ForHead(RE::TESNPC* a_npc);

	// Leveled actors run on a temporary NPC (FF......) copied from the template that was picked; the sculpt belongs to
	// the template. For a temporary NPC this returns the sculpt of the first NPC in her faceNPC chain, root face NPC or
	// TPLT chain that has one (empty otherwise / for any non-temporary NPC). Read-only: nothing is stored for the
	// temporary NPC.
	static SculptSource TemplateSculpt(RE::TESNPC* a_npc);

	template <class F>
	void ForEachConformedOffset(RE::TESNPC* a_npc, const SKEEFixedString& a_host, F&& a_func) const
	{
		if (const auto* entry = m_store.Find(a_npc)) {
			m_store.ForEachDelta(*entry, std::string_view(a_host.c_str(), a_host.length()),
				[&](std::uint16_t a_vertex, float a_x, float a_y, float a_z) { a_func(a_vertex, RE::NiPoint3(a_x, a_y, a_z)); });
		}
	}

private:
	using Sculpt = SKEE::PackedSculpt::Sculpt;

	// Parses one sculpt file's bytes; a_name is only used in log lines.
	static bool ParseSculpt(const char* a_data, std::size_t a_size, const std::string& a_name, Sculpt& a_out);

	// Adds one parsed sculpt for an NPC (and zeroes her face sliders). Returns false if the NPC isn't loaded.
	bool Add(RE::TESDataHandler* a_dataHandler, const std::string& a_plugin, RE::FormID a_localID, const Sculpt& a_sculpt);

	bool LoadPack(RE::TESDataHandler* a_dataHandler);
	void LoadFolder(RE::TESDataHandler* a_dataHandler);

	SKEE::PackedSculpt::Store<RE::TESNPC*> m_store;  // written only by LoadData, read-only afterwards

	mutable std::mutex              m_suppressedLock;
	std::unordered_set<RE::TESNPC*> m_suppressed;
};

extern bool g_loadNPCSculpts;

template <class F>
void SculptSource::ForEachOffset(const SKEEFixedString& a_host, F&& a_func) const
{
	if (stored) {
		if (auto sculptHost = stored->GetSculptHost(a_host, false)) {
			for (const auto& data : *sculptHost)
				a_func(data.first, data.second);
		}
	} else if (conformed) {
		NPCSculpts::GetSingleton().ForEachConformedOffset(conformed, a_host, a_func);
	}
}
