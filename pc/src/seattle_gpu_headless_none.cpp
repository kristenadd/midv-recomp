// SeattleGpuHeadless where no GPU backend is built yet (every platform but Windows, for now): --gpu is refused, and the
// headless tool draws with the Voodoo's software rasterizer as without it.
#include "seattle_gpu_headless.h"
#include "video/video_backend.h"

SeattleGpuHeadless::SeattleGpuHeadless() = default;
SeattleGpuHeadless::~SeattleGpuHeadless() = default;
bool SeattleGpuHeadless::start(Seattle &, const std::string &, int, int, std::string &err)
{
	err = "no GPU backend in this build";
	return false;
}
bool SeattleGpuHeadless::save(const std::string &) { return false; }
bool SeattleGpuHeadless::compare(double &mean, double &over24, double &over96) { mean = over24 = over96 = 0; return false; }
bool SeattleGpuHeadless::grab() { return false; }
