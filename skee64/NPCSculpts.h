#pragma once

// Per-NPC sculpt files for live-built NPC heads.
//
// NPCs moved to a UBE race get their heads built live, which ignores baked FaceGen. A data mod can ship each
// NPC's face as RaceMenu sculpt deltas, one file per NPC:
//   Data\SKSE\Plugins\UBENPCs\Sculpts\<Plugin>\<local FormID, 8 hex>.sculpt
// This registers them in the regular NPC sculpt storage, which live heads already apply (FaceMorphInterface::
// ApplyMorphs). The sculpt is the NPC's complete face, so her NAM9 face slider values are zeroed in memory to
// keep the engine from adding them a second time. NPCs without a file are untouched.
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
class SculptData;

class NPCSculpts
{
public:
	static NPCSculpts& GetSingleton();

	// Reads every sculpt file once at data load and zeroes the face sliders of the NPCs that have one.
	void LoadData();

	// Puts the loaded sculpts into the morph interface's sculpt storage, for NPCs that don't already have one
	// (presets applied later by other mods still replace ours). Sculpt hosts are keyed by string-table items
	// compared by pointer, and the string table is cleared on every revert, so this rebuilds the keys each time:
	// call it after data load and at the END of the revert callback (after g_stringTable.Revert()).
	// NPC sculpts are never written to the co-save (FaceMorphInterface::Save only stores the player's).
	void Register();

	// Leveled actors run on a temporary NPC (FF......) copied from the template that was picked; the sculpt is
	// registered on the template. For a temporary NPC this returns the sculpt of the first NPC in her faceNPC chain,
	// root face NPC or TPLT chain that has one (nullptr otherwise / for any non-temporary NPC). Read-only: nothing
	// is stored for the temporary NPC. Used where live heads read sculpts (FaceMorphInterface::ApplyMorph/s).
	static std::shared_ptr<SculptData> TemplateSculpt(RE::TESNPC* a_npc);

private:
	using HostDeltas = std::vector<std::pair<std::uint16_t, RE::NiPoint3>>;
	using NPCSculpt = std::vector<std::pair<std::string, HostDeltas>>;

	// Parses one sculpt file's bytes; a_name is only used in log lines.
	static bool ParseSculpt(const char* a_data, std::size_t a_size, const std::string& a_name, NPCSculpt& a_out);

	// Adds one parsed sculpt for an NPC (and zeroes her face sliders). Returns false if the NPC isn't loaded.
	bool Add(RE::TESDataHandler* a_dataHandler, const std::string& a_plugin, RE::FormID a_localID, NPCSculpt&& a_sculpt);

	bool LoadPack(RE::TESDataHandler* a_dataHandler);
	void LoadFolder(RE::TESDataHandler* a_dataHandler);

	std::unordered_map<RE::TESNPC*, NPCSculpt> m_sculpts;
};

extern bool g_loadNPCSculpts;
