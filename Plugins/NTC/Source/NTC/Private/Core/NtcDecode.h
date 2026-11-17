#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct NtcDecodedTexture
{
	std::string name;
	int first_channel = 0;
	int num_channels = 0;
	int width = 0;
	int height = 0;
	int mips = 1;
	bool srgb = false;
	/** 1/4/5/7，对应 BC1/BC4/BC5/BC7。 */
	int bc_format = 7;
	/** 各级 BCn 字节首尾相接，mip 0 在前。 */
	std::vector<uint8_t> bc_bytes;
	std::vector<int> mip_bytes;
};

struct NtcDecodeResult
{
	int width = 0;
	int height = 0;
	int mips = 1;
	int channels = 0;
	float bits_per_pixel = 0.f;
	std::string weight_type;
	std::vector<NtcDecodedTexture> textures;
};

bool ntc_prepare_runtime(std::string& out_error);
void ntc_runtime_shutdown();
bool ntc_decode_file(const uint8_t* file_bytes, size_t file_size, NtcDecodeResult& out, std::string& out_error);

void ntc_set_library_loaded(bool loaded);
bool ntc_is_library_loaded();
std::string ntc_library_version();
