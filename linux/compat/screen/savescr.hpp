#pragma once

// Terminal snapshot for ScreenObject restore mode.
class SaveScreen
{
public:
	explicit SaveScreen(rectangle Where);
	~SaveScreen();
	void Discard();
	SaveScreen(const SaveScreen&) = delete;
	SaveScreen& operator=(const SaveScreen&) = delete;
private:
	struct snapshot;
	std::unique_ptr<snapshot> Data;
};
