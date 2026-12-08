#pragma once
#include "common/String.h"
#include <memory>
#include <vector>

class GameSave;

class SaveFile {
public:
	SaveFile(ByteString filename, bool newLazyLoad = false);

	const GameSave *LazyGetGameSave();
	const GameSave *GetGameSave() const;
	std::unique_ptr<GameSave> TakeGameSave();
	void SetGameSave(std::unique_ptr<GameSave> newSameSave);
	const String &GetDisplayName() const;
	void SetDisplayName(String displayName);
	const ByteString &GetName() const;
	void SetFileName(ByteString fileName);
	const String &GetError() const;
	void SetLoadingError(String error);

	void LazyUnload();

	// [port] Chunked world saves (.ptw) are not GameSaves; the raw TPTW
	// container bytes ride on the SaveFile instead (v100.2.0).
	bool HasWorldData() const { return !worldData.empty(); }
	const std::vector<char> &GetWorldData() const { return worldData; }
	void SetWorldData(std::vector<char> newWorldData) { worldData = std::move(newWorldData); }
private:
	std::vector<char> worldData;
	std::unique_ptr<GameSave> gameSave;
	ByteString filename;
	String displayName;
	String loadingError;
	bool lazyLoad;
};
