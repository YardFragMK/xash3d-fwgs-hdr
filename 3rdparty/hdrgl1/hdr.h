// hdr.h - single-include interface of the GL1 HDR post-processing library.
//
// The library adds bloom, eye adaptation (glare after dark-to-bright
// transitions) and tone mapping to games that render with legacy OpenGL.
// It works on the finished back buffer, so it does not touch the game's own
// rendering state.
//
// Usage (game or engine side):
//   1. Check Hdr_GetAbiVersion() against HDR_ABI_VERSION before calling anything else.
//   2. After the GL context has been created and made current: Hdr_Init().
//   3. Whenever the window size changes (and once at startup): Hdr_Resize().
//   4. Every frame, right before SwapBuffers: Hdr_Render(deltaTimeSeconds),
//      then check Hdr_HasFaulted().
//   5. Before the GL context is destroyed: Hdr_Shutdown().
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#ifdef _WIN32
#ifdef HDR_BUILD
#define HDR_API __declspec(dllexport)
#else
#define HDR_API __declspec(dllimport)
#endif
#else
#define HDR_API
#endif

// Human readable version of the library.
#define HDR_VERSION_STRING "alpha 0.02"

// Incremented whenever the layout of HdrSettings or the meaning of an export changes.
// A host must refuse to use a library whose Hdr_GetAbiVersion() differs from this value.
#define HDR_ABI_VERSION 3

enum HdrTonemapper
{
	HDR_TONEMAP_REINHARD = 0,  // extended Reinhard, controlled by whitePoint
	HDR_TONEMAP_ACES = 1   // ACES filmic approximation
};

typedef struct HdrSettings
{
	// Bloom
	float bloomThreshold;     // exposed linear brightness above which pixels bloom
	float bloomKnee;          // softness of the threshold transition
	float bloomIntensity;     // strength of the bloom added to the scene

	// Fake HDR: expands near-white pixels so light sources and highlights
	// exceed 1.0 before tone mapping. 0 disables the expansion.
	float highlightExpand;

	// Eye adaptation
	int adaptationEnabled;  // 0 = fixed exposure (exposureBias only)
	float exposureKey;        // target average scene brightness (middle gray)
	float exposureBias;       // constant multiplier applied on top of the exposure
	float minExposure;        // lower clamp of the adapted exposure
	float maxExposure;        // upper clamp of the adapted exposure
	float exposureRiseSpeed;  // 1/sec, speed when the scene gets darker (exposure rises)
	float exposureFallSpeed;  // 1/sec, speed when the scene gets brighter (exposure falls)

	// Output
	int tonemapper;         // HdrTonemapper
	float whitePoint;         // linear value mapped to pure white (Reinhard only)
	float gamma;              // gamma of the game's back buffer, usually 2.2

	// Diagnostics: 0 = normal output, 1 = raw copy of the scene,
	// 2 = bloom only, 3 = adapted exposure as a gray level
	int debugView;
} HdrSettings;

// Returns HDR_ABI_VERSION as the library was built.
HDR_API int Hdr_GetAbiVersion( void );

// Returns HDR_VERSION_STRING as the library was built.
HDR_API const char *Hdr_GetVersionString( void );

// Fills the structure with sensible defaults.
HDR_API void Hdr_GetDefaultSettings( HdrSettings *out );

// Creates GL resources. The game's GL context must be current.
// Requires a compatibility (non-core) context of OpenGL 3.0 or newer.
// Returns 1 on success, 0 on failure (see Hdr_GetLastError). A failed call leaves nothing allocated.
HDR_API int Hdr_Init( void );

// Sets the size of the window's back buffer in pixels.
HDR_API void Hdr_Resize( int width, int height );

// Values are clamped to safe ranges, invalid numbers are replaced by defaults.
HDR_API void Hdr_SetSettings( const HdrSettings *settings );
HDR_API void Hdr_GetSettings( HdrSettings *out );

// Enables or disables the whole effect without destroying resources.
HDR_API void Hdr_SetEnabled( int enabled );

// Applies the effect to the current back buffer. Call right before SwapBuffers.
// Does nothing once the library has faulted.
HDR_API void Hdr_Render( float deltaTimeSeconds );

// Returns 1 after the library has disabled itself because of repeated OpenGL errors,
// an unexpected exception, a lost context or an unusable render target.
// The reason is available through Hdr_GetLastError.
HDR_API int Hdr_HasFaulted( void );

// Restarts eye adaptation from a neutral exposure (e.g. after a level change).
HDR_API void Hdr_ResetAdaptation( void );

// Releases GL resources. The game's GL context must still be current.
HDR_API void Hdr_Shutdown( void );

// Returns a description of the last error, or an empty string.
HDR_API const char *Hdr_GetLastError( void );

#ifdef __cplusplus
}
#endif
