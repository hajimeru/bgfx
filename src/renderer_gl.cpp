/*
 * Copyright 2011-2026 Branimir Karadzic. All rights reserved.
 * License: https://github.com/bkaradzic/bgfx/blob/master/LICENSE
 */

#include "bgfx_p.h"

#if (BGFX_CONFIG_RENDERER_OPENGLES || BGFX_CONFIG_RENDERER_OPENGL)
#	include "renderer_gl.h"
#	include <bx/timer.h>
#	include <bx/scanner.h>
#	include <bx/os.h>
#	include <cstdio>
#	include "emscripten.h"

namespace bgfx { namespace gl
{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
	struct EglGlFaultScope;
	static thread_local EglGlFaultScope* s_eglFaultScope;
	static void frameBufferValidate();
	static bool eglPreciseCheck(uint16_t _view, uint16_t _window);
	static thread_local uint32_t s_eglFaultSerial;
	static thread_local GlContext* s_eglQueryContext;
	static thread_local uint32_t s_eglQueryFrame;
	static constexpr GLenum kGlContextLost = 0x0507;

	struct EglGlEvent
	{
		const char* operation;
		void* actual;
		void* expected;
		uint32_t object;
	};

	struct EglGlFaultRecord
	{
		const char* file;
		const char* call;
		const char* phase;
		const char* origin;
		void* context;
		uint32_t lastFrame;
		uint32_t fault;
		uint32_t generation;
		GLenum error;
		uint16_t line;
		uint16_t window;
	};

	static thread_local EglGlEvent s_eglHistory[12] = {};
	static thread_local uint32_t s_eglHistoryCursor;
	static thread_local EglGlFaultRecord s_eglFaultRecords[16] = {};
	static thread_local uint32_t s_eglRecordCursor;

	static void finishEglGlFault(uint32_t _fault)
	{
		for (EglGlFaultRecord& record : s_eglFaultRecords)
		{
			if (record.fault == _fault)
			{
				record = {};
				return;
			}
		}
	}

	void recordEglGlState(const char* _operation, void* _actual, void* _expected, uint32_t _object)
	{
		s_eglHistory[s_eglHistoryCursor++ % BX_COUNTOF(s_eglHistory)] = { _operation, _actual, _expected, _object };
	}

	static bool isEglGlStrict()
	{
		static const bool strict = []()
		{
			char value[8] = {};
			uint32_t size = sizeof(value);
			return bx::getEnv(value, &size, "BGFX_EGL_GL_STRICT") && '1' == value[0];
		}();
		return strict;
	}

	struct EglGlFaultScope
	{
		void begin(GlContext& _glctx, const char* _stage, uint32_t _frame,
			uint16_t _view, uint16_t _window, const SwapChainGL* _swapChain, GLuint _fbo, GLuint _vao, uint32_t _generation = 0)
		{
			BX_ASSERT(NULL == s_eglFaultScope, "Nested EGL failure scope.");
			m_glctx = &_glctx;
			m_stage = _stage;
			m_frame = _frame;
			m_view = _view;
			m_window = _window;
			m_generation = _generation;
			m_precise = eglPreciseCheck(_view, _window);
			m_expected = _glctx.contextFor(_swapChain);
			m_fbo = _fbo;
			m_vao = _vao;
			m_fault = 0;
			m_itemSetup = false;
			m_rejectedSetup = false;
			m_acceptedItem = false;
			s_eglFaultScope = this;
			recordEglGlState(_stage, _glctx.currentContext(), m_expected, m_fbo);
			if (_glctx.m_contextLost)
			{
				m_fault = _glctx.m_contextLossFault;
				return;
			}
			const GLenum pending = glGetError();
			if (GL_NO_ERROR != pending)
			{
				fail(__FILE__, uint16_t(__LINE__), "scope entry", pending, "pending");
			}
		}

		uint32_t finish()
		{
			if (s_eglFaultScope == this)
			{
				s_eglFaultScope = NULL;
			}
			const uint32_t fault = m_fault;
			m_fault = 0;
			return fault;
		}

		void fail(const char* _file, uint16_t _line, const char* _call, GLenum _error, const char* _origin, bool _isStatus = false)
		{
			const bool ordinaryError = GL_INVALID_ENUM == _error
				|| GL_INVALID_VALUE == _error
				|| GL_INVALID_OPERATION == _error;
			const bool framebufferError = GL_INVALID_FRAMEBUFFER_OPERATION == _error;
			const bool contextLost = kGlContextLost == _error;
			if (isEglGlStrict() || (!_isStatus && !ordinaryError && !framebufferError && !contextLost) )
			{
				bgfx::fatal(_file, _line, Fatal::DebugCheck, "%s; GL error 0x%x: %s", _call, _error,
					contextLost ? "GL_CONTEXT_LOST" : glEnumName(_error));
				return;
			}
			if (m_glctx->m_contextLost)
			{
				m_fault = m_glctx->m_contextLossFault;
				return;
			}

			void* actual = m_glctx->currentContext();
			// These setters can be retried with fresh bindings before issuing GPU work.
			m_rejectedSetup = m_itemSetup && !_isStatus && ordinaryError
				&& NULL != actual && m_expected == actual && 0 == bx::strCmp(_origin, "call")
				&& (0 == bx::strCmp(_call, "glUniform", 9)
					|| 0 == bx::strCmp(_call, "glActiveTexture(", 16)
					|| 0 == bx::strCmp(_call, "glBindTexture(", 14)
					|| 0 == bx::strCmp(_call, "glBindSampler(", 14)
					|| 0 == bx::strCmp(_call, "glSamplerParameter", 18)
					|| 0 == bx::strCmp(_call, "glTexParameter", 14)
					|| 0 == bx::strCmp(_call, "glGenSamplers(", 14)
					|| 0 == bx::strCmp(_call, "glGenTextures(", 14)
					|| 0 == bx::strCmp(_call, "glTextureView(", 14)
					|| 0 == bx::strCmp(_call, "glBindImageTexture(", 19)
					|| 0 == bx::strCmp(_call, "glBindBufferBase(", 17));
			EglGlFaultRecord* match = NULL;
			for (EglGlFaultRecord& previous : s_eglFaultRecords)
			{
				if (previous.file == _file && previous.call == _call
				&& previous.phase == m_stage && previous.origin == _origin
				&& previous.context == actual && previous.line == _line
				&& previous.window == m_window && previous.generation == m_generation && previous.error == _error)
				{
					match = &previous;
					break;
				}
			}

			if (!contextLost && NULL != match && m_frame - match->lastFrame < 120)
			{
				m_fault = match->fault;
				match->lastFrame = m_frame;
				return;
			}

			if (NULL == match)
			{
				match = &s_eglFaultRecords[s_eglRecordCursor++ % BX_COUNTOF(s_eglFaultRecords)];
			}
			m_fault = ++s_eglFaultSerial;
			*match = { _file, _call, m_stage, _origin, actual, m_frame, m_fault, m_generation, _error, _line, m_window };
			bgfx::trace(_file, _line
				, "EGL GL fault #%u error=0x%x operation=%s origin=%s phase=%s frame=%u view=%u window=%u window_generation=%u actualContext=%p expectedContext=%p fbo=%u vao=%u revision=%s renderer=%s\n"
				, m_fault, _error, _call, _origin, m_stage, m_frame, m_view, m_window, m_generation
				, actual, m_expected, m_fbo, m_vao, BGFX_REV_SHA1
				, NULL == actual || contextLost ? "unavailable" : reinterpret_cast<const char*>(glGetString(GL_RENDERER))
				);
			const uint32_t count = bx::min(s_eglHistoryCursor, uint32_t(BX_COUNTOF(s_eglHistory)) );
			for (uint32_t ii = s_eglHistoryCursor - count; ii < s_eglHistoryCursor; ++ii)
			{
				const EglGlEvent& event = s_eglHistory[ii % BX_COUNTOF(s_eglHistory)];
				bgfx::trace(_file, _line
					, "EGL GL fault #%u history=%s actualContext=%p expectedContext=%p object=%u\n"
					, m_fault, event.operation, event.actual, event.expected, event.object
					);
			}
			if (contextLost)
			{
				m_glctx->abandon(m_fault);
				bgfx::trace(_file, _line, "EGL GL fault #%u action=retire-device error=0x%x window=%u frame=%u window_generation=%u\n"
					, m_fault, _error, m_window, m_frame, m_generation);
				notifyOpenGLFault({ OpenGLFaultAction::RetireDevice, m_fault, m_frame, m_view, m_window, 0, m_generation, NULL, NULL });
			}
		}

		GlContext* m_glctx = NULL;
		const char* m_stage = NULL;
		void* m_expected = NULL;
		uint32_t m_fault = 0;
		uint32_t m_frame = 0;
		uint32_t m_generation = 0;
		uint16_t m_view = UINT16_MAX;
		uint16_t m_window = UINT16_MAX;
		GLuint m_fbo = 0;
		GLuint m_vao = 0;
		bool m_itemSetup = false;
		bool m_rejectedSetup = false;
		bool m_acceptedItem = false;
		bool m_precise = false;
	};

	static int32_t eglDiagnosticSelection(const char* _name)
	{
		char value[16] = {};
		uint32_t size = sizeof(value);
		int32_t selection = -1;
		if (bx::getEnv(value, &size, _name) )
		{
			bx::fromString(&selection, value);
		}
		return selection;
	}

	static bool eglPreciseCheck(uint16_t _view, uint16_t _window)
	{
		static const int32_t view = eglDiagnosticSelection("BGFX_EGL_GL_PRECHECK_VIEW");
		static const int32_t window = eglDiagnosticSelection("BGFX_EGL_GL_PRECHECK_WINDOW");
		return (view >= 0 || window >= 0) && (view < 0 || view == _view) && (window < 0 || window == _window);
	}

	bool allowEglGlCall()
	{
		return NULL == s_eglFaultScope || 0 == s_eglFaultScope->m_fault;
	}

	static void releaseEglFailedSetupObject(const char* _call, void (GL_APIENTRY* _release)(GLsizei, const GLuint*), GLuint _id)
	{
		EglGlFaultScope& scope = *s_eglFaultScope;
		if (0 != _id && !scope.m_glctx->m_contextLost && NULL != scope.m_expected
		&& scope.m_expected == scope.m_glctx->currentContext())
		{
			_release(1, &_id);
			const GLenum error = glGetError();
			if (GL_NO_ERROR != error)
			{
				bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=release-temporary-object operation=%s object=%u error=0x%x\n"
					, scope.m_fault, _call, _id, error);
				if (kGlContextLost == error)
				{
					scope.fail(__FILE__, uint16_t(__LINE__), _call, error, "cleanup");
				}
			}
		}
	}

	bool prepareEglGlCall(const char* _file, uint16_t _line, const char* _call)
	{
		if (!allowEglGlCall())
		{
			return false;
		}

		EglGlFaultScope* scope = s_eglFaultScope;
		if (NULL != scope && scope->m_precise)
		{
			const GLenum pending = glGetError();
			if (GL_NO_ERROR != pending)
			{
				scope->fail(_file, _line, _call, pending, "pending");
				return false;
			}
		}
		return true;
	}

	void checkEglGlCall(const char* _file, uint16_t _line, const char* _call)
	{
		if (BX_ENABLED(BGFX_CONFIG_DEBUG) || NULL != s_eglFaultScope)
		{
			const GLenum error = glGetError();
			if (GL_NO_ERROR != error)
			{
				if (NULL != s_eglFaultScope)
				{
					s_eglFaultScope->fail(_file, _line, _call, error, "call");
				}
				else
				{
					bgfx::fatal(_file, _line, Fatal::DebugCheck, "%s; GL error 0x%x: %s", _call, error, glEnumName(error) );
				}
			}
		}
	}

	static const char* eglShaderStage(GLenum _type)
	{
		switch (_type)
		{
		case GL_VERTEX_SHADER:   return "vertex";
		case GL_FRAGMENT_SHADER: return "fragment";
		case GL_COMPUTE_SHADER:  return "compute";
		default:                 return "unknown";
		}
	}

	static void reportEglShaderStatus(const char* _call, GLenum _status, GLuint _object,
		const char* _stage, void (GL_APIENTRY* _getInfoLog)(GLuint, GLsizei, GLsizei*, GLchar*))
	{
		EglGlFaultScope& scope = *s_eglFaultScope;
		const uint32_t before = s_eglFaultSerial;
		scope.fail(__FILE__, uint16_t(__LINE__), _call, _status, "status", true);
		if (before == s_eglFaultSerial || scope.m_glctx->m_contextLost)
		{
			return;
		}

		const uint32_t fault = scope.m_fault;
		char driverLog[1024] = {};
		if (0 != _object && NULL != _getInfoLog && NULL != scope.m_expected
		&&  scope.m_expected == scope.m_glctx->currentContext())
		{
			_getInfoLog(_object, sizeof(driverLog), NULL, driverLog);
			checkEglGlCall(__FILE__, uint16_t(__LINE__), "read shader/program info log");
		}
		bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u shaderStage=%s object=%u driverLog=%s\n"
			, fault, _stage, _object, driverLog);
	}

	static void discardEglShaderObject(const char* _call, void (GL_APIENTRY* _destroy)(GLuint), GLuint _object)
	{
		const EglGlFaultScope& scope = *s_eglFaultScope;
		if (0 != _object && !scope.m_glctx->m_contextLost && NULL != scope.m_expected
		&&  scope.m_expected == scope.m_glctx->currentContext())
		{
			_destroy(_object);
			checkEglGlCall(__FILE__, uint16_t(__LINE__), _call);
		}
	}

	static EglGlFaultScope describeEglOptionalCall(const char* _phase)
	{
		EglGlFaultScope fault;
		if (NULL != s_eglFaultScope)
		{
			fault = *s_eglFaultScope;
		}
		else
		{
			fault.m_glctx = s_eglQueryContext;
			fault.m_expected = s_eglQueryContext->contextFor(NULL);
			fault.m_frame = s_eglQueryFrame;
		}
		fault.m_stage = _phase;
		return fault;
	}

	bool prepareEglOptionalGlCall(const char* _file, uint16_t _line)
	{
		if (!allowEglGlCall())
		{
			return false;
		}
		const GLenum pending = glGetError();
		if (GL_NO_ERROR == pending)
		{
			return true;
		}
		if (NULL != s_eglFaultScope)
		{
			s_eglFaultScope->fail(_file, _line, "before optional GL operation", pending, "pending");
		}
		else
		{
			EglGlFaultScope fault = describeEglOptionalCall("query-boundary");
			fault.fail(_file, _line, "before optional GL operation", pending, "pending");
		}
		return false;
	}

	bool checkEglOptionalGlCall(const char* _file, uint16_t _line, const char* _call, OptionalGlCall _kind)
	{
		const GLenum error = glGetError();
		if (GL_NO_ERROR == error)
		{
			return true;
		}

		const bool allocation = OptionalGlCall::QueryAllocation == _kind;
		const bool annotation = OptionalGlCall::Annotation == _kind;
		const bool localError = GL_INVALID_OPERATION == error
			|| GL_INVALID_ENUM == error
			|| GL_INVALID_VALUE == error
			|| (allocation && GL_OUT_OF_MEMORY == error);
		EglGlFaultScope fault = describeEglOptionalCall(annotation ? "annotation" : allocation ? "query-pool-setup" : "gpu-query");
		fault.fail(_file, _line, _call, error, "call", localError);
		if (0 != fault.m_fault)
		{
			const char* action = annotation ? "drop-annotation" : allocation ? "disable-query-pool" : "drop-query";
			bgfx::trace(_file, _line, "EGL GL fault #%u action=%s frame=%u\n", fault.m_fault, action, fault.m_frame);
		}
		return false;
	}
#endif

	static char s_viewName[BGFX_CONFIG_MAX_VIEWS][BGFX_CONFIG_MAX_VIEW_NAME];

	inline void setViewType(ViewId _view, const bx::StringView _str)
	{
		if (BX_ENABLED(BGFX_CONFIG_DEBUG_ANNOTATION || BGFX_CONFIG_PROFILER) )
		{
			bx::memCopy(&s_viewName[_view][3], _str.getPtr(), _str.getLength() );
		}
	}

	struct PrimInfo
	{
		GLenum m_type;
		uint32_t m_min;
		uint32_t m_div;
		uint32_t m_sub;
	};

	static const PrimInfo s_primInfo[] =
	{
		{ GL_TRIANGLES,      3, 3, 0 },
		{ GL_TRIANGLE_STRIP, 3, 1, 2 },
		{ GL_LINES,          2, 2, 0 },
		{ GL_LINE_STRIP,     2, 1, 1 },
		{ GL_POINTS,         1, 1, 0 },
		{ GL_ZERO,           0, 0, 0 },
	};
	static_assert(Topology::Count == BX_COUNTOF(s_primInfo)-1);

	static const char* s_attribName[] =
	{
		"a_position",
		"a_normal",
		"a_tangent",
		"a_bitangent",
		"a_color0",
		"a_color1",
		"a_color2",
		"a_color3",
		"a_indices",
		"a_weight",
		"a_texcoord0",
		"a_texcoord1",
		"a_texcoord2",
		"a_texcoord3",
		"a_texcoord4",
		"a_texcoord5",
		"a_texcoord6",
		"a_texcoord7",
		"a_texcoord8",
		"a_texcoord9",
		"a_texcoord10",
		"a_texcoord11",
		"a_texcoord12",
		"a_texcoord13",
		"a_texcoord14",
		"a_texcoord15",
	};
	static_assert(Attrib::Count == BX_COUNTOF(s_attribName) );

	static const char* s_instanceDataName[] =
	{
		"i_data0",
		"i_data1",
		"i_data2",
		"i_data3",
		"i_data4",
		"i_data5",
		"i_data6",
		"i_data7",
		"i_data8",
		"i_data9",
		"i_data10",
		"i_data11",
		"i_data12",
		"i_data13",
		"i_data14",
		"i_data15",
	};
	static_assert(BGFX_CONFIG_MAX_INSTANCE_DATA_COUNT == BX_COUNTOF(s_instanceDataName) );

	static const GLenum s_access[] =
	{
		GL_READ_ONLY,
		GL_WRITE_ONLY,
		GL_READ_WRITE,
	};
	static_assert(Access::Count == BX_COUNTOF(s_access) );

	static const GLenum s_attribType[] =
	{
		GL_BYTE,                        // Int8
		GL_UNSIGNED_BYTE,               // Uint8
		GL_UNSIGNED_INT_2_10_10_10_REV, // Uint10
		GL_SHORT,                       // Int16
		GL_UNSIGNED_SHORT,              // Uint16
		GL_HALF_FLOAT,                  // Half
		GL_FLOAT,                       // Float
		GL_INT,                         // Int32
		GL_UNSIGNED_INT,                // Uint32
	};
	static_assert(AttribType::Count == BX_COUNTOF(s_attribType) );

	struct Blend
	{
		GLenum m_src;
		GLenum m_dst;
		bool m_factor;
	};

	static const Blend s_blendFactor[] =
	{
		{ 0,                           0,                           false }, // ignored
		{ GL_ZERO,                     GL_ZERO,                     false }, // ZERO
		{ GL_ONE,                      GL_ONE,                      false }, // ONE
		{ GL_SRC_COLOR,                GL_SRC_COLOR,                false }, // SRC_COLOR
		{ GL_ONE_MINUS_SRC_COLOR,      GL_ONE_MINUS_SRC_COLOR,      false }, // INV_SRC_COLOR
		{ GL_SRC_ALPHA,                GL_SRC_ALPHA,                false }, // SRC_ALPHA
		{ GL_ONE_MINUS_SRC_ALPHA,      GL_ONE_MINUS_SRC_ALPHA,      false }, // INV_SRC_ALPHA
		{ GL_DST_ALPHA,                GL_DST_ALPHA,                false }, // DST_ALPHA
		{ GL_ONE_MINUS_DST_ALPHA,      GL_ONE_MINUS_DST_ALPHA,      false }, // INV_DST_ALPHA
		{ GL_DST_COLOR,                GL_DST_COLOR,                false }, // DST_COLOR
		{ GL_ONE_MINUS_DST_COLOR,      GL_ONE_MINUS_DST_COLOR,      false }, // INV_DST_COLOR
		{ GL_SRC_ALPHA_SATURATE,       GL_ONE,                      false }, // SRC_ALPHA_SAT
		{ GL_CONSTANT_COLOR,           GL_CONSTANT_COLOR,           true  }, // FACTOR
		{ GL_ONE_MINUS_CONSTANT_COLOR, GL_ONE_MINUS_CONSTANT_COLOR, true  }, // INV_FACTOR
	};

	static const GLenum s_blendEquation[] =
	{
		GL_FUNC_ADD,
		GL_FUNC_SUBTRACT,
		GL_FUNC_REVERSE_SUBTRACT,
		GL_MIN,
		GL_MAX,
	};

	static const GLenum s_cmpFunc[] =
	{
		0, // ignored
		GL_LESS,
		GL_LEQUAL,
		GL_EQUAL,
		GL_GEQUAL,
		GL_GREATER,
		GL_NOTEQUAL,
		GL_NEVER,
		GL_ALWAYS,
	};

	static const GLenum s_stencilOp[] =
	{
		GL_ZERO,
		GL_KEEP,
		GL_REPLACE,
		GL_INCR_WRAP,
		GL_INCR,
		GL_DECR_WRAP,
		GL_DECR,
		GL_INVERT,
	};

	static const GLenum s_stencilFace[] =
	{
		GL_FRONT_AND_BACK,
		GL_FRONT,
		GL_BACK,
	};

	static GLenum s_textureAddress[] =
	{
		GL_REPEAT,
		GL_MIRRORED_REPEAT,
		GL_CLAMP_TO_EDGE,
		GL_CLAMP_TO_BORDER,
	};

	static const GLenum s_textureFilterMag[] =
	{
		GL_LINEAR,
		GL_NEAREST,
		GL_LINEAR,
	};

	static const GLenum s_textureFilterMin[][3] =
	{
		{ GL_LINEAR,  GL_LINEAR_MIPMAP_LINEAR,  GL_LINEAR_MIPMAP_NEAREST  },
		{ GL_NEAREST, GL_NEAREST_MIPMAP_LINEAR, GL_NEAREST_MIPMAP_NEAREST },
		{ GL_LINEAR,  GL_LINEAR_MIPMAP_LINEAR,  GL_LINEAR_MIPMAP_NEAREST  },
	};

	struct TextureFormatInfo
	{
		GLenum m_internalFmt;
		GLenum m_internalFmtSrgb;
		GLenum m_fmt;
		GLenum m_fmtSrgb;
		GLenum m_type;
		bool   m_supported;
		GLint  m_mapping[4];
	};

// In desktop OpenGL 4+ and OpenGL ES 3.0+, specific GL formats GL_x_INTEGER are used for integer textures.
// For older desktop OpenGL contexts, GL names without _INTEGER suffix were used.
// See http://docs.gl/gl4/glTexImage2D, http://docs.gl/gl3/glTexImage2D, http://docs.gl/es3/glTexImage2D
#if BGFX_CONFIG_RENDERER_OPENGL >= 40 || BGFX_CONFIG_RENDERER_OPENGLES
#	define RED_INTEGER  GL_RED_INTEGER
#	define RG_INTEGER   GL_RG_INTEGER
#	define RGB_INTEGER  GL_RGB_INTEGER
#	define RGBA_INTEGER GL_RGBA_INTEGER
#else
#	define RED_INTEGER  GL_RED
#	define RG_INTEGER   GL_RG
#	define RGB_INTEGER  GL_RGB
#	define RGBA_INTEGER GL_RGBA
#endif

	static TextureFormatInfo s_textureFormat[] =
	{
#define $_ -1
#define $0 GL_ZERO
#define $1 GL_ONE
#define $R GL_RED
#define $G GL_GREEN
#define $B GL_BLUE
#define $A GL_ALPHA
		{ GL_COMPRESSED_RGBA_S3TC_DXT1_EXT,            GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT,       GL_COMPRESSED_RGBA_S3TC_DXT1_EXT,            GL_COMPRESSED_RGBA_S3TC_DXT1_EXT,            GL_ZERO,                         false, { $_, $_, $_, $_ } }, // BC1
		{ GL_COMPRESSED_RGBA_S3TC_DXT3_EXT,            GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT,       GL_COMPRESSED_RGBA_S3TC_DXT3_EXT,            GL_COMPRESSED_RGBA_S3TC_DXT3_EXT,            GL_ZERO,                         false, { $_, $_, $_, $_ } }, // BC2
		{ GL_COMPRESSED_RGBA_S3TC_DXT5_EXT,            GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT,       GL_COMPRESSED_RGBA_S3TC_DXT5_EXT,            GL_COMPRESSED_RGBA_S3TC_DXT5_EXT,            GL_ZERO,                         false, { $_, $_, $_, $_ } }, // BC3
		{ GL_COMPRESSED_LUMINANCE_LATC1_EXT,           GL_ZERO,                                      GL_COMPRESSED_LUMINANCE_LATC1_EXT,           GL_COMPRESSED_LUMINANCE_LATC1_EXT,           GL_ZERO,                         false, { $_, $_, $_, $_ } }, // BC4
		{ GL_COMPRESSED_SIGNED_LUMINANCE_LATC1_EXT,    GL_ZERO,                                      GL_COMPRESSED_SIGNED_LUMINANCE_LATC1_EXT,    GL_COMPRESSED_SIGNED_LUMINANCE_LATC1_EXT,    GL_ZERO,                         false, { $_, $_, $_, $_ } }, // BC4S
		{ GL_COMPRESSED_LUMINANCE_ALPHA_LATC2_EXT,     GL_ZERO,                                      GL_COMPRESSED_LUMINANCE_ALPHA_LATC2_EXT,     GL_COMPRESSED_LUMINANCE_ALPHA_LATC2_EXT,     GL_ZERO,                         false, { $_, $_, $_, $_ } }, // BC5
		{ GL_COMPRESSED_SIGNED_LUMINANCE_ALPHA_LATC2_EXT, GL_ZERO,                                   GL_COMPRESSED_SIGNED_LUMINANCE_ALPHA_LATC2_EXT, GL_COMPRESSED_SIGNED_LUMINANCE_ALPHA_LATC2_EXT, GL_ZERO,                         false, { $_, $_, $_, $_ } }, // BC5S
		{ GL_COMPRESSED_RGB_BPTC_SIGNED_FLOAT_ARB,     GL_ZERO,                                      GL_COMPRESSED_RGB_BPTC_SIGNED_FLOAT_ARB,     GL_COMPRESSED_RGB_BPTC_SIGNED_FLOAT_ARB,     GL_ZERO,                         false, { $_, $_, $_, $_ } }, // BC6H
		{ GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT_ARB,   GL_ZERO,                                      GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT_ARB,   GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT_ARB,   GL_ZERO,                         false, { $_, $_, $_, $_ } }, // BC6HU
		{ GL_COMPRESSED_RGBA_BPTC_UNORM_ARB,           GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM_ARB,      GL_COMPRESSED_RGBA_BPTC_UNORM_ARB,           GL_COMPRESSED_RGBA_BPTC_UNORM_ARB,           GL_ZERO,                         false, { $_, $_, $_, $_ } }, // BC7
		{ GL_ETC1_RGB8_OES,                            GL_ZERO,                                      GL_ETC1_RGB8_OES,                            GL_ETC1_RGB8_OES,                            GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ETC1
		{ GL_COMPRESSED_RGB8_ETC2,                     GL_COMPRESSED_SRGB8_ETC2,                     GL_COMPRESSED_RGB8_ETC2,                     GL_COMPRESSED_RGB8_ETC2,                     GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ETC2
		{ GL_COMPRESSED_RGBA8_ETC2_EAC,                GL_COMPRESSED_SRGB8_ALPHA8_ETC2_EAC,          GL_COMPRESSED_RGBA8_ETC2_EAC,                GL_COMPRESSED_RGBA8_ETC2_EAC,                GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ETC2A
		{ GL_COMPRESSED_RGB8_PUNCHTHROUGH_ALPHA1_ETC2, GL_COMPRESSED_SRGB8_PUNCHTHROUGH_ALPHA1_ETC2, GL_COMPRESSED_RGB8_PUNCHTHROUGH_ALPHA1_ETC2, GL_COMPRESSED_RGB8_PUNCHTHROUGH_ALPHA1_ETC2, GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ETC2A1
		{ GL_COMPRESSED_R11_EAC,                       GL_ZERO,                                      GL_COMPRESSED_R11_EAC,                       GL_COMPRESSED_R11_EAC,                       GL_ZERO,                         false, { $_, $_, $_, $_ } }, // EACR11 UNORM
		{ GL_COMPRESSED_SIGNED_R11_EAC,                GL_ZERO,                                      GL_COMPRESSED_SIGNED_R11_EAC,                GL_COMPRESSED_SIGNED_R11_EAC,                GL_ZERO,                         false, { $_, $_, $_, $_ } }, // EACR11 SNORM
		{ GL_COMPRESSED_RG11_EAC,                      GL_ZERO,                                      GL_COMPRESSED_RG11_EAC,                      GL_COMPRESSED_RG11_EAC,                      GL_ZERO,                         false, { $_, $_, $_, $_ } }, // EACRG11 UNORM
		{ GL_COMPRESSED_SIGNED_RG11_EAC,               GL_ZERO,                                      GL_COMPRESSED_SIGNED_RG11_EAC,               GL_COMPRESSED_SIGNED_RG11_EAC,               GL_ZERO,                         false, { $_, $_, $_, $_ } }, // EACRG11 SNORM
		{ GL_COMPRESSED_RGB_PVRTC_2BPPV1_IMG,          GL_COMPRESSED_SRGB_PVRTC_2BPPV1_EXT,          GL_COMPRESSED_RGB_PVRTC_2BPPV1_IMG,          GL_COMPRESSED_RGB_PVRTC_2BPPV1_IMG,          GL_ZERO,                         false, { $_, $_, $_, $_ } }, // PTC12
		{ GL_COMPRESSED_RGB_PVRTC_4BPPV1_IMG,          GL_COMPRESSED_SRGB_PVRTC_4BPPV1_EXT,          GL_COMPRESSED_RGB_PVRTC_4BPPV1_IMG,          GL_COMPRESSED_RGB_PVRTC_4BPPV1_IMG,          GL_ZERO,                         false, { $_, $_, $_, $_ } }, // PTC14
		{ GL_COMPRESSED_RGBA_PVRTC_2BPPV1_IMG,         GL_COMPRESSED_SRGB_ALPHA_PVRTC_2BPPV1_EXT,    GL_COMPRESSED_RGBA_PVRTC_2BPPV1_IMG,         GL_COMPRESSED_RGBA_PVRTC_2BPPV1_IMG,         GL_ZERO,                         false, { $_, $_, $_, $_ } }, // PTC12A
		{ GL_COMPRESSED_RGBA_PVRTC_4BPPV1_IMG,         GL_COMPRESSED_SRGB_ALPHA_PVRTC_4BPPV1_EXT,    GL_COMPRESSED_RGBA_PVRTC_4BPPV1_IMG,         GL_COMPRESSED_RGBA_PVRTC_4BPPV1_IMG,         GL_ZERO,                         false, { $_, $_, $_, $_ } }, // PTC14A
		{ GL_COMPRESSED_RGBA_PVRTC_2BPPV2_IMG,         GL_ZERO,                                      GL_COMPRESSED_RGBA_PVRTC_2BPPV2_IMG,         GL_COMPRESSED_RGBA_PVRTC_2BPPV2_IMG,         GL_ZERO,                         false, { $_, $_, $_, $_ } }, // PTC22
		{ GL_COMPRESSED_RGBA_PVRTC_4BPPV2_IMG,         GL_ZERO,                                      GL_COMPRESSED_RGBA_PVRTC_4BPPV2_IMG,         GL_COMPRESSED_RGBA_PVRTC_4BPPV2_IMG,         GL_ZERO,                         false, { $_, $_, $_, $_ } }, // PTC24
		{ GL_ATC_RGB_AMD,                              GL_ZERO,                                      GL_ATC_RGB_AMD,                              GL_ATC_RGB_AMD,                              GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ATC
		{ GL_ATC_RGBA_EXPLICIT_ALPHA_AMD,              GL_ZERO,                                      GL_ATC_RGBA_EXPLICIT_ALPHA_AMD,              GL_ATC_RGBA_EXPLICIT_ALPHA_AMD,              GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ATCE
		{ GL_ATC_RGBA_INTERPOLATED_ALPHA_AMD,          GL_ZERO,                                      GL_ATC_RGBA_INTERPOLATED_ALPHA_AMD,          GL_ATC_RGBA_INTERPOLATED_ALPHA_AMD,          GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ATCI
		{ GL_COMPRESSED_RGBA_ASTC_4x4_KHR,             GL_COMPRESSED_SRGB8_ASTC_4x4_KHR,             GL_COMPRESSED_RGBA_ASTC_4x4_KHR,             GL_COMPRESSED_RGBA_ASTC_4x4_KHR,             GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ASTC4x4
		{ GL_COMPRESSED_RGBA_ASTC_5x4_KHR,             GL_COMPRESSED_SRGB8_ASTC_5x4_KHR,             GL_COMPRESSED_RGBA_ASTC_5x4_KHR,             GL_COMPRESSED_RGBA_ASTC_5x4_KHR,             GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ASTC5x4
		{ GL_COMPRESSED_RGBA_ASTC_5x5_KHR,             GL_COMPRESSED_SRGB8_ASTC_5x5_KHR,             GL_COMPRESSED_RGBA_ASTC_5x5_KHR,             GL_COMPRESSED_RGBA_ASTC_5x5_KHR,             GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ASTC5x5
		{ GL_COMPRESSED_RGBA_ASTC_6x5_KHR,             GL_COMPRESSED_SRGB8_ASTC_6x5_KHR,             GL_COMPRESSED_RGBA_ASTC_6x5_KHR,             GL_COMPRESSED_RGBA_ASTC_6x5_KHR,             GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ASTC6x5
		{ GL_COMPRESSED_RGBA_ASTC_6x6_KHR,             GL_COMPRESSED_SRGB8_ASTC_6x6_KHR,             GL_COMPRESSED_RGBA_ASTC_6x6_KHR,             GL_COMPRESSED_RGBA_ASTC_6x6_KHR,             GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ASTC6x6
		{ GL_COMPRESSED_RGBA_ASTC_8x5_KHR,             GL_COMPRESSED_SRGB8_ASTC_8x5_KHR,             GL_COMPRESSED_RGBA_ASTC_8x5_KHR,             GL_COMPRESSED_RGBA_ASTC_8x5_KHR,             GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ASTC8x5
		{ GL_COMPRESSED_RGBA_ASTC_8x6_KHR,             GL_COMPRESSED_SRGB8_ASTC_8x6_KHR,             GL_COMPRESSED_RGBA_ASTC_8x6_KHR,             GL_COMPRESSED_RGBA_ASTC_8x6_KHR,             GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ASTC8x6
		{ GL_COMPRESSED_RGBA_ASTC_8x8_KHR,             GL_COMPRESSED_SRGB8_ASTC_8x8_KHR,             GL_COMPRESSED_RGBA_ASTC_8x8_KHR,             GL_COMPRESSED_RGBA_ASTC_8x8_KHR,             GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ASTC8x8
		{ GL_COMPRESSED_RGBA_ASTC_10x5_KHR,            GL_COMPRESSED_SRGB8_ASTC_10x5_KHR,            GL_COMPRESSED_RGBA_ASTC_10x5_KHR,            GL_COMPRESSED_RGBA_ASTC_10x5_KHR,            GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ASTC10x5
		{ GL_COMPRESSED_RGBA_ASTC_10x6_KHR,            GL_COMPRESSED_SRGB8_ASTC_10x6_KHR,            GL_COMPRESSED_RGBA_ASTC_10x6_KHR,            GL_COMPRESSED_RGBA_ASTC_10x6_KHR,            GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ASTC10x6
		{ GL_COMPRESSED_RGBA_ASTC_10x8_KHR,            GL_COMPRESSED_SRGB8_ASTC_10x8_KHR,            GL_COMPRESSED_RGBA_ASTC_10x8_KHR,            GL_COMPRESSED_RGBA_ASTC_10x8_KHR,            GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ASTC10x8
		{ GL_COMPRESSED_RGBA_ASTC_10x10_KHR,           GL_COMPRESSED_SRGB8_ASTC_10x10_KHR,           GL_COMPRESSED_RGBA_ASTC_10x10_KHR,           GL_COMPRESSED_RGBA_ASTC_10x10_KHR,           GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ASTC10x10
		{ GL_COMPRESSED_RGBA_ASTC_12x10_KHR,           GL_COMPRESSED_SRGB8_ASTC_12x10_KHR,           GL_COMPRESSED_RGBA_ASTC_12x10_KHR,           GL_COMPRESSED_RGBA_ASTC_12x10_KHR,           GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ASTC12x10
		{ GL_COMPRESSED_RGBA_ASTC_12x12_KHR,           GL_COMPRESSED_SRGB8_ASTC_12x12_KHR,           GL_COMPRESSED_RGBA_ASTC_12x12_KHR,           GL_COMPRESSED_RGBA_ASTC_12x12_KHR,           GL_ZERO,                         false, { $_, $_, $_, $_ } }, // ASTC12x12
		{ GL_ZERO,                                     GL_ZERO,                                      GL_ZERO,                                     GL_ZERO,                                     GL_ZERO,                         false, { $_, $_, $_, $_ } }, // Unknown
		{ GL_ZERO,                                     GL_ZERO,                                      GL_ZERO,                                     GL_ZERO,                                     GL_ZERO,                         false, { $_, $_, $_, $_ } }, // R1
		{ GL_ALPHA,                                    GL_ZERO,                                      GL_ALPHA,                                    GL_ALPHA,                                    GL_UNSIGNED_BYTE,                false, { $_, $_, $_, $_ } }, // A8
		{ GL_R8,                                       GL_ZERO,                                      GL_RED,                                      GL_RED,                                      GL_UNSIGNED_BYTE,                false, { $_, $_, $_, $_ } }, // R8
		{ GL_R8I,                                      GL_ZERO,                                      RED_INTEGER,                                 GL_RED_INTEGER,                              GL_BYTE,                         false, { $_, $_, $_, $_ } }, // R8I
		{ GL_R8UI,                                     GL_ZERO,                                      RED_INTEGER,                                 GL_RED_INTEGER,                              GL_UNSIGNED_BYTE,                false, { $_, $_, $_, $_ } }, // R8U
		{ GL_R8_SNORM,                                 GL_ZERO,                                      GL_RED,                                      GL_RED,                                      GL_BYTE,                         false, { $_, $_, $_, $_ } }, // R8S
		{ GL_R16,                                      GL_ZERO,                                      GL_RED,                                      GL_RED,                                      GL_UNSIGNED_SHORT,               false, { $_, $_, $_, $_ } }, // R16
		{ GL_R16I,                                     GL_ZERO,                                      RED_INTEGER,                                 GL_RED_INTEGER,                              GL_SHORT,                        false, { $_, $_, $_, $_ } }, // R16I
		{ GL_R16UI,                                    GL_ZERO,                                      RED_INTEGER,                                 GL_RED_INTEGER,                              GL_UNSIGNED_SHORT,               false, { $_, $_, $_, $_ } }, // R16U
		{ GL_R16F,                                     GL_ZERO,                                      GL_RED,                                      GL_RED,                                      GL_HALF_FLOAT,                   false, { $_, $_, $_, $_ } }, // R16F
		{ GL_R16_SNORM,                                GL_ZERO,                                      GL_RED,                                      GL_RED,                                      GL_SHORT,                        false, { $_, $_, $_, $_ } }, // R16S
		{ GL_R32I,                                     GL_ZERO,                                      RED_INTEGER,                                 GL_RED_INTEGER,                              GL_INT,                          false, { $_, $_, $_, $_ } }, // R32I
		{ GL_R32UI,                                    GL_ZERO,                                      RED_INTEGER,                                 GL_RED_INTEGER,                              GL_UNSIGNED_INT,                 false, { $_, $_, $_, $_ } }, // R32U
		{ GL_R32F,                                     GL_ZERO,                                      GL_RED,                                      GL_RED,                                      GL_FLOAT,                        false, { $_, $_, $_, $_ } }, // R32F
		{ GL_RG8,                                      GL_ZERO,                                      GL_RG,                                       GL_RG,                                       GL_UNSIGNED_BYTE,                false, { $_, $_, $_, $_ } }, // RG8
		{ GL_RG8I,                                     GL_ZERO,                                      RG_INTEGER,                                  GL_RG_INTEGER,                               GL_BYTE,                         false, { $_, $_, $_, $_ } }, // RG8I
		{ GL_RG8UI,                                    GL_ZERO,                                      RG_INTEGER,                                  GL_RG_INTEGER,                               GL_UNSIGNED_BYTE,                false, { $_, $_, $_, $_ } }, // RG8U
		{ GL_RG8_SNORM,                                GL_ZERO,                                      GL_RG,                                       GL_RG,                                       GL_BYTE,                         false, { $_, $_, $_, $_ } }, // RG8S
		{ GL_RG16,                                     GL_ZERO,                                      GL_RG,                                       GL_RG,                                       GL_UNSIGNED_SHORT,               false, { $_, $_, $_, $_ } }, // RG16
		{ GL_RG16I,                                    GL_ZERO,                                      RG_INTEGER,                                  GL_RG_INTEGER,                               GL_SHORT,                        false, { $_, $_, $_, $_ } }, // RG16I
		{ GL_RG16UI,                                   GL_ZERO,                                      RG_INTEGER,                                  GL_RG_INTEGER,                               GL_UNSIGNED_SHORT,               false, { $_, $_, $_, $_ } }, // RG16U
		{ GL_RG16F,                                    GL_ZERO,                                      GL_RG,                                       GL_RG,                                       GL_HALF_FLOAT,                   false, { $_, $_, $_, $_ } }, // RG16F
		{ GL_RG16_SNORM,                               GL_ZERO,                                      GL_RG,                                       GL_RG,                                       GL_SHORT,                        false, { $_, $_, $_, $_ } }, // RG16S
		{ GL_RG32I,                                    GL_ZERO,                                      RG_INTEGER,                                  GL_RG_INTEGER,                               GL_INT,                          false, { $_, $_, $_, $_ } }, // RG32I
		{ GL_RG32UI,                                   GL_ZERO,                                      RG_INTEGER,                                  GL_RG_INTEGER,                               GL_UNSIGNED_INT,                 false, { $_, $_, $_, $_ } }, // RG32U
		{ GL_RG32F,                                    GL_ZERO,                                      GL_RG,                                       GL_RG,                                       GL_FLOAT,                        false, { $_, $_, $_, $_ } }, // RG32F
		{ GL_RGB8,                                     GL_SRGB8,                                     GL_RGB,                                      GL_RGB,                                      GL_UNSIGNED_BYTE,                false, { $_, $_, $_, $_ } }, // RGB8
		{ GL_RGB8I,                                    GL_ZERO,                                      RGB_INTEGER,                                 GL_RGB_INTEGER,                              GL_BYTE,                         false, { $_, $_, $_, $_ } }, // RGB8I
		{ GL_RGB8UI,                                   GL_ZERO,                                      RGB_INTEGER,                                 GL_RGB_INTEGER,                              GL_UNSIGNED_BYTE,                false, { $_, $_, $_, $_ } }, // RGB8U
		{ GL_RGB8_SNORM,                               GL_ZERO,                                      GL_RGB,                                      GL_RGB,                                      GL_BYTE,                         false, { $_, $_, $_, $_ } }, // RGB8S
		{ GL_RGB9_E5,                                  GL_ZERO,                                      GL_RGB,                                      GL_RGB,                                      GL_UNSIGNED_INT_5_9_9_9_REV,     false, { $_, $_, $_, $_ } }, // RGB9E5F
		{ GL_RGBA8,                                    GL_SRGB8_ALPHA8,                              GL_BGRA,                                     GL_BGRA,                                     GL_UNSIGNED_BYTE,                false, { $_, $_, $_, $_ } }, // BGRA8
		{ GL_RGBA8,                                    GL_SRGB8_ALPHA8,                              GL_RGBA,                                     GL_RGBA,                                     GL_UNSIGNED_BYTE,                false, { $_, $_, $_, $_ } }, // RGBA8
		{ GL_RGBA8I,                                   GL_ZERO,                                      RGBA_INTEGER,                                GL_RGBA_INTEGER,                             GL_BYTE,                         false, { $_, $_, $_, $_ } }, // RGBA8I
		{ GL_RGBA8UI,                                  GL_ZERO,                                      RGBA_INTEGER,                                GL_RGBA_INTEGER,                             GL_UNSIGNED_BYTE,                false, { $_, $_, $_, $_ } }, // RGBA8U
		{ GL_RGBA8_SNORM,                              GL_ZERO,                                      GL_RGBA,                                     GL_RGBA,                                     GL_BYTE,                         false, { $_, $_, $_, $_ } }, // RGBA8S
		{ GL_RGBA16,                                   GL_ZERO,                                      GL_RGBA,                                     GL_RGBA,                                     GL_UNSIGNED_SHORT,               false, { $_, $_, $_, $_ } }, // RGBA16
		{ GL_RGBA16I,                                  GL_ZERO,                                      RGBA_INTEGER,                                GL_RGBA_INTEGER,                             GL_SHORT,                        false, { $_, $_, $_, $_ } }, // RGBA16I
		{ GL_RGBA16UI,                                 GL_ZERO,                                      RGBA_INTEGER,                                GL_RGBA_INTEGER,                             GL_UNSIGNED_SHORT,               false, { $_, $_, $_, $_ } }, // RGBA16U
		{ GL_RGBA16F,                                  GL_ZERO,                                      GL_RGBA,                                     GL_RGBA,                                     GL_HALF_FLOAT,                   false, { $_, $_, $_, $_ } }, // RGBA16F
		{ GL_RGBA16_SNORM,                             GL_ZERO,                                      GL_RGBA,                                     GL_RGBA,                                     GL_SHORT,                        false, { $_, $_, $_, $_ } }, // RGBA16S
		{ GL_RGBA32I,                                  GL_ZERO,                                      RGBA_INTEGER,                                GL_RGBA_INTEGER,                             GL_INT,                          false, { $_, $_, $_, $_ } }, // RGBA32I
		{ GL_RGBA32UI,                                 GL_ZERO,                                      RGBA_INTEGER,                                GL_RGBA_INTEGER,                             GL_UNSIGNED_INT,                 false, { $_, $_, $_, $_ } }, // RGBA32U
		{ GL_RGBA32F,                                  GL_ZERO,                                      GL_RGBA,                                     GL_RGBA,                                     GL_FLOAT,                        false, { $_, $_, $_, $_ } }, // RGBA32F
		{ GL_RGB565,                                   GL_ZERO,                                      GL_RGB,                                      GL_RGB,                                      GL_UNSIGNED_SHORT_5_6_5,         false, { $_, $_, $_, $_ } }, // B5G6R5
		{ GL_RGB565,                                   GL_ZERO,                                      GL_RGB,                                      GL_RGB,                                      GL_UNSIGNED_SHORT_5_6_5,         false, { $_, $_, $_, $_ } }, // R5G6B5
		{ GL_RGBA4,                                    GL_ZERO,                                      GL_BGRA,                                     GL_BGRA,                                     GL_UNSIGNED_SHORT_4_4_4_4_REV,   false, { $_, $_, $_, $_ } }, // BGRA4
		{ GL_RGBA4,                                    GL_ZERO,                                      GL_RGBA,                                     GL_RGBA,                                     GL_UNSIGNED_SHORT_4_4_4_4_REV,   false, { $_, $_, $_, $_ } }, // RGBA4
		{ GL_RGB5_A1,                                  GL_ZERO,                                      GL_BGRA,                                     GL_BGRA,                                     GL_UNSIGNED_SHORT_1_5_5_5_REV,   false, { $_, $_, $_, $_ } }, // BGR5A1
		{ GL_RGB5_A1,                                  GL_ZERO,                                      GL_RGBA,                                     GL_RGBA,                                     GL_UNSIGNED_SHORT_1_5_5_5_REV,   false, { $_, $_, $_, $_ } }, // RGB5A1
		{ GL_RGB10_A2,                                 GL_ZERO,                                      GL_RGBA,                                     GL_RGBA,                                     GL_UNSIGNED_INT_2_10_10_10_REV,  false, { $_, $_, $_, $_ } }, // RGB10A2
		{ GL_RGB10_A2UI,                               GL_ZERO,                                      GL_RGBA_INTEGER,                             GL_RGBA_INTEGER,                             GL_UNSIGNED_INT_2_10_10_10_REV,  false, { $_, $_, $_, $_ } }, // RGB10A2U
		{ GL_R11F_G11F_B10F,                           GL_ZERO,                                      GL_RGB,                                      GL_RGB,                                      GL_UNSIGNED_INT_10F_11F_11F_REV, false, { $_, $_, $_, $_ } }, // RG11B10F
		{ GL_ZERO,                                     GL_ZERO,                                      GL_ZERO,                                     GL_ZERO,                                     GL_ZERO,                         false, { $_, $_, $_, $_ } }, // UnknownDepth
		{ GL_DEPTH_COMPONENT16,                        GL_ZERO,                                      GL_DEPTH_COMPONENT,                          GL_DEPTH_COMPONENT,                          GL_UNSIGNED_SHORT,               false, { $_, $_, $_, $_ } }, // D16
		{ GL_DEPTH_COMPONENT24,                        GL_ZERO,                                      GL_DEPTH_COMPONENT,                          GL_DEPTH_COMPONENT,                          GL_UNSIGNED_INT,                 false, { $_, $_, $_, $_ } }, // D24
		{ GL_DEPTH24_STENCIL8,                         GL_ZERO,                                      GL_DEPTH_STENCIL,                            GL_DEPTH_STENCIL,                            GL_UNSIGNED_INT_24_8,            false, { $_, $_, $_, $_ } }, // D24S8
		{ GL_DEPTH_COMPONENT32,                        GL_ZERO,                                      GL_DEPTH_COMPONENT,                          GL_DEPTH_COMPONENT,                          GL_UNSIGNED_INT,                 false, { $_, $_, $_, $_ } }, // D32
		{ GL_DEPTH_COMPONENT32F,                       GL_ZERO,                                      GL_DEPTH_COMPONENT,                          GL_DEPTH_COMPONENT,                          GL_FLOAT,                        false, { $_, $_, $_, $_ } }, // D16F
		{ GL_DEPTH_COMPONENT32F,                       GL_ZERO,                                      GL_DEPTH_COMPONENT,                          GL_DEPTH_COMPONENT,                          GL_FLOAT,                        false, { $_, $_, $_, $_ } }, // D24F
		{ GL_DEPTH_COMPONENT32F,                       GL_ZERO,                                      GL_DEPTH_COMPONENT,                          GL_DEPTH_COMPONENT,                          GL_FLOAT,                        false, { $_, $_, $_, $_ } }, // D32F
		{ GL_DEPTH32F_STENCIL8,                        GL_ZERO,                                      GL_DEPTH_STENCIL,                            GL_DEPTH_STENCIL,                            GL_FLOAT_32_UNSIGNED_INT_24_8_REV, false, { $_, $_, $_, $_ } }, // D32FS8
		{ GL_STENCIL_INDEX8,                           GL_ZERO,                                      GL_STENCIL_INDEX,                            GL_STENCIL_INDEX,                            GL_UNSIGNED_BYTE,                false, { $_, $_, $_, $_ } }, // D0S8
#undef $_
#undef $0
#undef $1
#undef $R
#undef $G
#undef $B
#undef $A
	};
	static_assert(TextureFormat::Count == BX_COUNTOF(s_textureFormat) );

	static bool s_textureFilter[TextureFormat::Count+1];

	static GLenum s_rboFormat[] =
	{
		GL_ZERO,               // BC1
		GL_ZERO,               // BC2
		GL_ZERO,               // BC3
		GL_ZERO,               // BC4
		GL_ZERO,               // BC4S
		GL_ZERO,               // BC5
		GL_ZERO,               // BC5S
		GL_ZERO,               // BC6H
		GL_ZERO,               // BC6HU
		GL_ZERO,               // BC7
		GL_ZERO,               // ETC1
		GL_ZERO,               // ETC2
		GL_ZERO,               // ETC2A
		GL_ZERO,               // ETC2A1
		GL_ZERO,               // EACR11 UNORM
		GL_ZERO,               // EACR11 SNORM
		GL_ZERO,               // EACRG11 UNORM
		GL_ZERO,               // EACRG11 SNORM
		GL_ZERO,               // PTC12
		GL_ZERO,               // PTC14
		GL_ZERO,               // PTC12A
		GL_ZERO,               // PTC14A
		GL_ZERO,               // PTC22
		GL_ZERO,               // PTC24
		GL_ZERO,               // ATC
		GL_ZERO,               // ATCE
		GL_ZERO,               // ATCI
		GL_ZERO,               // ASTC4x4
		GL_ZERO,               // ASTC5x4
		GL_ZERO,               // ASTC5x5
		GL_ZERO,               // ASTC6x5
		GL_ZERO,               // ASTC6x6
		GL_ZERO,               // ASTC8x5
		GL_ZERO,               // ASTC8x6
		GL_ZERO,               // ASTC8x8
		GL_ZERO,               // ASTC10x5
		GL_ZERO,               // ASTC10x6
		GL_ZERO,               // ASTC10x8
		GL_ZERO,               // ASTC10x10
		GL_ZERO,               // ASTC12x10
		GL_ZERO,               // ASTC12x12
		GL_ZERO,               // Unknown
		GL_ZERO,               // R1
		GL_ALPHA,              // A8
		GL_R8,                 // R8
		GL_R8I,                // R8I
		GL_R8UI,               // R8U
		GL_R8_SNORM,           // R8S
		GL_R16,                // R16
		GL_R16I,               // R16I
		GL_R16UI,              // R16U
		GL_R16F,               // R16F
		GL_R16_SNORM,          // R16S
		GL_R32I,               // R32I
		GL_R32UI,              // R32U
		GL_R32F,               // R32F
		GL_RG8,                // RG8
		GL_RG8I,               // RG8I
		GL_RG8UI,              // RG8U
		GL_RG8_SNORM,          // RG8S
		GL_RG16,               // RG16
		GL_RG16I,              // RG16I
		GL_RG16UI,             // RG16U
		GL_RG16F,              // RG16F
		GL_RG16_SNORM,         // RG16S
		GL_RG32I,              // RG32I
		GL_RG32UI,             // RG32U
		GL_RG32F,              // RG32F
		GL_RGB8,               // RGB8
		GL_RGB8I,              // RGB8I
		GL_RGB8UI,             // RGB8UI
		GL_RGB8_SNORM,         // RGB8S
		GL_RGB9_E5,            // RGB9E5F
		GL_RGBA8,              // BGRA8
		GL_RGBA8,              // RGBA8
		GL_RGBA8I,             // RGBA8I
		GL_RGBA8UI,            // RGBA8UI
		GL_RGBA8_SNORM,        // RGBA8S
		GL_RGBA16,             // RGBA16
		GL_RGBA16I,            // RGBA16I
		GL_RGBA16UI,           // RGBA16U
		GL_RGBA16F,            // RGBA16F
		GL_RGBA16_SNORM,       // RGBA16S
		GL_RGBA32I,            // RGBA32I
		GL_RGBA32UI,           // RGBA32U
		GL_RGBA32F,            // RGBA32F
		GL_RGB565,             // B5G6R5
		GL_RGB565,             // R5G6B5
		GL_RGBA4,              // BGRA4
		GL_RGBA4,              // RGBA4
		GL_RGB5_A1,            // BGR5A1
		GL_RGB5_A1,            // RGB5A1
		GL_RGB10_A2,           // RGB10A2
		GL_RGB10_A2UI,         // RGB10A2U
		GL_R11F_G11F_B10F,     // RG11B10F
		GL_ZERO,               // UnknownDepth
		GL_DEPTH_COMPONENT16,  // D16
		GL_DEPTH_COMPONENT24,  // D24
		GL_DEPTH24_STENCIL8,   // D24S8
#if BGFX_CONFIG_RENDERER_OPENGLES
		GL_DEPTH_COMPONENT32F, // D32
#else
		GL_DEPTH_COMPONENT32,  // D32
#endif // BGFX_CONFIG_RENDERER_OPENGLES
		GL_DEPTH_COMPONENT32F, // D16F
		GL_DEPTH_COMPONENT32F, // D24F
		GL_DEPTH_COMPONENT32F, // D32F
		GL_DEPTH32F_STENCIL8,  // D32FS8
		GL_STENCIL_INDEX8,     // D0S8
	};
	static_assert(TextureFormat::Count == BX_COUNTOF(s_rboFormat) );

	static GLenum s_imageFormat[] =
	{
		GL_ZERO,           // BC1
		GL_ZERO,           // BC2
		GL_ZERO,           // BC3
		GL_ZERO,           // BC4
		GL_ZERO,           // BC4S
		GL_ZERO,           // BC5
		GL_ZERO,           // BC5S
		GL_ZERO,           // BC6H
		GL_ZERO,           // BC6HU
		GL_ZERO,           // BC7
		GL_ZERO,           // ETC1
		GL_ZERO,           // ETC2
		GL_ZERO,           // ETC2A
		GL_ZERO,           // ETC2A1
		GL_ZERO,           // EACR11 UNORM
		GL_ZERO,           // EACR11 SNORM
		GL_ZERO,           // EACRG11 UNORM
		GL_ZERO,           // EACRG11 SNORM
		GL_ZERO,           // PTC12
		GL_ZERO,           // PTC14
		GL_ZERO,           // PTC12A
		GL_ZERO,           // PTC14A
		GL_ZERO,           // PTC22
		GL_ZERO,           // PTC24
		GL_ZERO,           // ATC
		GL_ZERO,           // ATCE
		GL_ZERO,           // ATCI
		GL_ZERO,           // ASTC4x4
		GL_ZERO,           // ASTC5x4
		GL_ZERO,           // ASTC5x5
		GL_ZERO,           // ASTC6x5
		GL_ZERO,           // ASTC6x6
		GL_ZERO,           // ASTC8x5
		GL_ZERO,           // ASTC8x6
		GL_ZERO,           // ASTC8x8
		GL_ZERO,           // ASTC10x5
		GL_ZERO,           // ASTC10x6
		GL_ZERO,           // ASTC10x8
		GL_ZERO,           // ASTC10x10
		GL_ZERO,           // ASTC12x10
		GL_ZERO,           // ASTC12x12
		GL_ZERO,           // Unknown
		GL_ZERO,           // R1
		GL_ALPHA,          // A8
		GL_R8,             // R8
		GL_R8I,            // R8I
		GL_R8UI,           // R8UI
		GL_R8_SNORM,       // R8S
		GL_R16,            // R16
		GL_R16I,           // R16I
		GL_R16UI,          // R16U
		GL_R16F,           // R16F
		GL_R16_SNORM,      // R16S
		GL_R32I,           // R32I
		GL_R32UI,          // R32U
		GL_R32F,           // R32F
		GL_RG8,            // RG8
		GL_RG8I,           // RG8I
		GL_RG8UI,          // RG8U
		GL_RG8_SNORM,      // RG8S
		GL_RG16,           // RG16
		GL_RG16I,          // RG16I
		GL_RG16UI,         // RG16U
		GL_RG16F,          // RG16F
		GL_RG16_SNORM,     // RG16S
		GL_RG32I,          // RG32I
		GL_RG32UI,         // RG32U
		GL_RG32F,          // RG32F
		GL_RGB8,           // RGB8
		GL_RGB8I,          // RGB8I
		GL_RGB8UI,         // RGB8UI
		GL_RGB8_SNORM,     // RGB8S
		GL_RGB9_E5,        // RGB9E5F
		GL_RGBA8,          // BGRA8
		GL_RGBA8,          // RGBA8
		GL_RGBA8I,         // RGBA8I
		GL_RGBA8UI,        // RGBA8UI
		GL_RGBA8_SNORM,    // RGBA8S
		GL_RGBA16,         // RGBA16
		GL_RGBA16I,        // RGBA16I
		GL_RGBA16UI,       // RGBA16U
		GL_RGBA16F,        // RGBA16F
		GL_RGBA16_SNORM,   // RGBA16S
		GL_RGBA32I,        // RGBA32I
		GL_RGBA32UI,       // RGBA32U
		GL_RGBA32F,        // RGBA32F
		GL_RGB565,         // B5G6R5
		GL_RGB565,         // R5G6B5
		GL_RGBA4,          // BGRA4
		GL_RGBA4,          // RGBA4
		GL_RGB5_A1,        // BGR5A1
		GL_RGB5_A1,        // RGB5A1
		GL_RGB10_A2,       // RGB10A2
		GL_RGB10_A2UI,     // RGB10A2U
		GL_R11F_G11F_B10F, // RG11B10F
		GL_ZERO,           // UnknownDepth
		GL_ZERO,           // D16
		GL_ZERO,           // D24
		GL_ZERO,           // D24S8
		GL_ZERO,           // D32
		GL_ZERO,           // D16F
		GL_ZERO,           // D24F
		GL_ZERO,           // D32F
		GL_ZERO,           // D32FS8
		GL_ZERO,           // D0S8
	};
	static_assert(TextureFormat::Count == BX_COUNTOF(s_imageFormat) );

	struct Extension
	{
		enum Enum
		{
			AMD_conservative_depth,
			AMD_multi_draw_indirect,

			ANGLE_depth_texture,
			ANGLE_framebuffer_blit,
			ANGLE_framebuffer_multisample,
			ANGLE_instanced_arrays,
			ANGLE_texture_compression_dxt1,
			ANGLE_texture_compression_dxt3,
			ANGLE_texture_compression_dxt5,
			ANGLE_timer_query,
			ANGLE_translated_shader_source,

			APPLE_texture_format_BGRA8888,
			APPLE_texture_max_level,

			ARB_clip_control,
			ARB_compute_shader,
			ARB_conservative_depth,
			ARB_copy_image,
			ARB_debug_label,
			ARB_debug_output,
			ARB_depth_buffer_float,
			ARB_depth_clamp,
			ARB_draw_buffers_blend,
			ARB_draw_indirect,
			ARB_draw_instanced,
			ARB_ES3_compatibility,
			ARB_framebuffer_object,
			ARB_framebuffer_sRGB,
			ARB_get_program_binary,
			ARB_half_float_pixel,
			ARB_half_float_vertex,
			ARB_indirect_parameters,
			ARB_instanced_arrays,
			ARB_internalformat_query,
			ARB_internalformat_query2,
			ARB_invalidate_subdata,
			ARB_map_buffer_range,
			ARB_multi_draw_indirect,
			ARB_multisample,
			ARB_occlusion_query,
			ARB_occlusion_query2,
			ARB_program_interface_query,
			ARB_provoking_vertex,
			ARB_sampler_objects,
			ARB_seamless_cube_map,
			ARB_shader_bit_encoding,
			ARB_shader_image_load_store,
			ARB_shader_storage_buffer_object,
			ARB_shader_texture_lod,
			ARB_shader_viewport_layer_array,
			ARB_stencil_texturing,
			ARB_texture_compression_bptc,
			ARB_texture_compression_rgtc,
			ARB_texture_cube_map_array,
			ARB_texture_float,
			ARB_texture_multisample,
			ARB_texture_rg,
			ARB_texture_rgb10_a2ui,
			ARB_texture_stencil8,
			ARB_texture_storage,
			ARB_texture_swizzle,
			ARB_texture_view,
			ARB_timer_query,
			ARB_uniform_buffer_object,
			ARB_vertex_array_object,
			ARB_vertex_type_2_10_10_10_rev,

			ATI_meminfo,

			CHROMIUM_color_buffer_float_rgb,
			CHROMIUM_color_buffer_float_rgba,
			CHROMIUM_depth_texture,
			CHROMIUM_framebuffer_multisample,
			CHROMIUM_texture_compression_dxt3,
			CHROMIUM_texture_compression_dxt5,

			EXT_bgra,
			EXT_blend_color,
			EXT_blend_minmax,
			EXT_blend_subtract,
			EXT_color_buffer_half_float,
			EXT_color_buffer_float,
			EXT_copy_image,
			EXT_compressed_ETC1_RGB8_sub_texture,
			EXT_debug_label,
			EXT_debug_marker,
			EXT_debug_tool,
			EXT_discard_framebuffer,
			EXT_disjoint_timer_query,
			EXT_draw_buffers,
			EXT_draw_instanced,
			EXT_memory_object,
			EXT_instanced_arrays,
			EXT_frag_depth,
			EXT_framebuffer_blit,
			EXT_framebuffer_object,
			EXT_framebuffer_sRGB,
			EXT_gpu_shader4,
			EXT_multi_draw_indirect,
			EXT_occlusion_query_boolean,
			EXT_packed_float,
			EXT_read_format_bgra,
			EXT_shader_image_load_store,
			EXT_shader_texture_lod,
			EXT_shadow_samplers,
			EXT_sRGB_write_control,
			EXT_texture_array,
			EXT_texture_compression_dxt1,
			EXT_texture_compression_latc,
			EXT_texture_compression_rgtc,
			EXT_texture_compression_s3tc,
			EXT_texture_cube_map_array,
			EXT_texture_filter_anisotropic,
			EXT_texture_format_BGRA8888,
			EXT_texture_rg,
			EXT_texture_shared_exponent,
			EXT_texture_snorm,
			EXT_texture_sRGB,
			EXT_texture_storage,
			EXT_texture_swizzle,
			EXT_texture_view,
			EXT_texture_type_2_10_10_10_REV,
			EXT_timer_query,
			EXT_unpack_subimage,
			EXT_sRGB,
			EXT_multisampled_render_to_texture,

			GOOGLE_depth_texture,

			IMG_multisampled_render_to_texture,
			IMG_read_format,
			IMG_shader_binary,
			IMG_texture_compression_pvrtc,
			IMG_texture_compression_pvrtc2,
			IMG_texture_format_BGRA8888,

			INTEL_fragment_shader_ordering,

			KHR_debug,
			KHR_no_error,

			MOZ_WEBGL_compressed_texture_s3tc,
			MOZ_WEBGL_depth_texture,

			NV_conservative_raster,
			NV_copy_image,
			NV_draw_buffers,
			NV_draw_instanced,
			NV_instanced_arrays,
			NV_occlusion_query,
			NV_texture_border_clamp,
			NVX_gpu_memory_info,

			OES_copy_image,
			OES_compressed_ETC1_RGB8_texture,
			OES_depth24,
			OES_depth32,
			OES_depth_texture,
			OES_element_index_uint,
			OES_fragment_precision_high,
			OES_fbo_render_mipmap,
			OES_get_program_binary,
			OES_required_internalformat,
			OES_packed_depth_stencil,
			OES_read_format,
			OES_rgb8_rgba8,
			OES_standard_derivatives,
			OES_texture_3D,
			OES_texture_float,
			OES_texture_float_linear,
			OES_texture_npot,
			OES_texture_half_float,
			OES_texture_half_float_linear,
			OES_texture_stencil8,
			OES_texture_storage_multisample_2d_array,
			OES_texture_view,
			OES_vertex_array_object,
			OES_vertex_half_float,
			OES_vertex_type_10_10_10_2,

			WEBGL_color_buffer_float,
			WEBGL_compressed_texture_etc1,
			WEBGL_compressed_texture_s3tc,
			WEBGL_compressed_texture_pvrtc,
			WEBGL_depth_texture,
			WEBGL_draw_buffers,

			WEBKIT_EXT_texture_filter_anisotropic,
			WEBKIT_WEBGL_compressed_texture_s3tc,
			WEBKIT_WEBGL_depth_texture,

			Count
		};

		const char* m_name;
		bool m_supported;
		bool m_initialize;
	};

	// Extension registry
	//
	// ANGLE:
	// https://github.com/google/angle/tree/master/extensions
	//
	// CHROMIUM:
	// https://chromium.googlesource.com/chromium/src.git/+/refs/heads/git-svn/gpu/GLES2/extensions/CHROMIUM
	//
	// EGL:
	// https://www.khronos.org/registry/egl/extensions/
	//
	// GL:
	// https://www.opengl.org/registry/
	//
	// GLES:
	// https://www.khronos.org/registry/gles/extensions/
	//
	// WEBGL:
	// https://www.khronos.org/registry/webgl/extensions/
	//
	static Extension s_extension[] =
	{
		{ "AMD_conservative_depth",                   false,                             true  },
		{ "AMD_multi_draw_indirect",                  false,                             true  },

		{ "ANGLE_depth_texture",                      false,                             true  },
		{ "ANGLE_framebuffer_blit",                   false,                             true  },
		{ "ANGLE_framebuffer_multisample",            false,                             false },
		{ "ANGLE_instanced_arrays",                   false,                             true  },
		{ "ANGLE_texture_compression_dxt1",           false,                             true  },
		{ "ANGLE_texture_compression_dxt3",           false,                             true  },
		{ "ANGLE_texture_compression_dxt5",           false,                             true  },
		{ "ANGLE_timer_query",                        false,                             true  },
		{ "ANGLE_translated_shader_source",           false,                             true  },

		{ "APPLE_texture_format_BGRA8888",            false,                             true  },
		{ "APPLE_texture_max_level",                  false,                             true  },

		{ "ARB_clip_control",                         BGFX_CONFIG_RENDERER_OPENGL >= 43, true  },
		{ "ARB_compute_shader",                       BGFX_CONFIG_RENDERER_OPENGL >= 43, true  },
		{ "ARB_conservative_depth",                   BGFX_CONFIG_RENDERER_OPENGL >= 42, true  },
		{ "ARB_copy_image",                           BGFX_CONFIG_RENDERER_OPENGL >= 42, true  },
		{ "ARB_debug_label",                          false,                             true  },
		{ "ARB_debug_output",                         BGFX_CONFIG_RENDERER_OPENGL >= 43, true  },
		{ "ARB_depth_buffer_float",                   BGFX_CONFIG_RENDERER_OPENGL >= 33, true  },
		{ "ARB_depth_clamp",                          BGFX_CONFIG_RENDERER_OPENGL >= 32, true  },
		{ "ARB_draw_buffers_blend",                   BGFX_CONFIG_RENDERER_OPENGL >= 40, true  },
		{ "ARB_draw_indirect",                        BGFX_CONFIG_RENDERER_OPENGL >= 40, true  },
		{ "ARB_draw_instanced",                       BGFX_CONFIG_RENDERER_OPENGL >= 33, true  },
		{ "ARB_ES3_compatibility",                    BGFX_CONFIG_RENDERER_OPENGL >= 43, true  },
		{ "ARB_framebuffer_object",                   BGFX_CONFIG_RENDERER_OPENGL >= 30, true  },
		{ "ARB_framebuffer_sRGB",                     BGFX_CONFIG_RENDERER_OPENGL >= 30, true  },
		{ "ARB_get_program_binary",                   BGFX_CONFIG_RENDERER_OPENGL >= 41, true  },
		{ "ARB_half_float_pixel",                     BGFX_CONFIG_RENDERER_OPENGL >= 30, true  },
		{ "ARB_half_float_vertex",                    BGFX_CONFIG_RENDERER_OPENGL >= 30, true  },
		{ "ARB_indirect_parameters",                  BGFX_CONFIG_RENDERER_OPENGL >= 46, true  },
		{ "ARB_instanced_arrays",                     BGFX_CONFIG_RENDERER_OPENGL >= 33, true  },
		{ "ARB_internalformat_query",                 BGFX_CONFIG_RENDERER_OPENGL >= 42, true  },
		{ "ARB_internalformat_query2",                BGFX_CONFIG_RENDERER_OPENGL >= 43, true  },
		{ "ARB_invalidate_subdata",                   BGFX_CONFIG_RENDERER_OPENGL >= 43, true  },
		{ "ARB_map_buffer_range",                     BGFX_CONFIG_RENDERER_OPENGL >= 30, true  },
		{ "ARB_multi_draw_indirect",                  BGFX_CONFIG_RENDERER_OPENGL >= 43, true  },
		{ "ARB_multisample",                          false,                             true  },
		{ "ARB_occlusion_query",                      BGFX_CONFIG_RENDERER_OPENGL >= 33, true  },
		{ "ARB_occlusion_query2",                     BGFX_CONFIG_RENDERER_OPENGL >= 33, true  },
		{ "ARB_program_interface_query",              BGFX_CONFIG_RENDERER_OPENGL >= 43, true  },
		{ "ARB_provoking_vertex",                     BGFX_CONFIG_RENDERER_OPENGL >= 32, true  },
		{ "ARB_sampler_objects",                      BGFX_CONFIG_RENDERER_OPENGL >= 33, true  },
		{ "ARB_seamless_cube_map",                    BGFX_CONFIG_RENDERER_OPENGL >= 32, true  },
		{ "ARB_shader_bit_encoding",                  BGFX_CONFIG_RENDERER_OPENGL >= 33, true  },
		{ "ARB_shader_image_load_store",              BGFX_CONFIG_RENDERER_OPENGL >= 42, true  },
		{ "ARB_shader_storage_buffer_object",         BGFX_CONFIG_RENDERER_OPENGL >= 43, true  },
		{ "ARB_shader_texture_lod",                   BGFX_CONFIG_RENDERER_OPENGL >= 30, true  },
		{ "ARB_shader_viewport_layer_array",          false,                             true  },
		{ "ARB_stencil_texturing",                    BGFX_CONFIG_RENDERER_OPENGL >= 43, true  },
		{ "ARB_texture_compression_bptc",             BGFX_CONFIG_RENDERER_OPENGL >= 44, true  },
		{ "ARB_texture_compression_rgtc",             BGFX_CONFIG_RENDERER_OPENGL >= 30, true  },
		{ "ARB_texture_cube_map_array",               BGFX_CONFIG_RENDERER_OPENGL >= 40, true  },
		{ "ARB_texture_float",                        BGFX_CONFIG_RENDERER_OPENGL >= 30, true  },
		{ "ARB_texture_multisample",                  BGFX_CONFIG_RENDERER_OPENGL >= 32, true  },
		{ "ARB_texture_rg",                           BGFX_CONFIG_RENDERER_OPENGL >= 30, true  },
		{ "ARB_texture_rgb10_a2ui",                   BGFX_CONFIG_RENDERER_OPENGL >= 33, true  },
		{ "ARB_texture_stencil8",                     false,                             true  },
		{ "ARB_texture_storage",                      BGFX_CONFIG_RENDERER_OPENGL >= 42, true  },
		{ "ARB_texture_swizzle",                      BGFX_CONFIG_RENDERER_OPENGL >= 33, true  },
		{ "ARB_texture_view",                         BGFX_CONFIG_RENDERER_OPENGL >= 43, true  },
		{ "ARB_timer_query",                          BGFX_CONFIG_RENDERER_OPENGL >= 33, true  },
		{ "ARB_uniform_buffer_object",                BGFX_CONFIG_RENDERER_OPENGL >= 31, true  },
		{ "ARB_vertex_array_object",                  BGFX_CONFIG_RENDERER_OPENGL >= 30, true  },
		{ "ARB_vertex_type_2_10_10_10_rev",           false,                             true  },

		{ "ATI_meminfo",                              false,                             true  },

		{ "CHROMIUM_color_buffer_float_rgb",          false,                             true  },
		{ "CHROMIUM_color_buffer_float_rgba",         false,                             true  },
		{ "CHROMIUM_depth_texture",                   false,                             true  },
		{ "CHROMIUM_framebuffer_multisample",         false,                             true  },
		{ "CHROMIUM_texture_compression_dxt3",        false,                             true  },
		{ "CHROMIUM_texture_compression_dxt5",        false,                             true  },

		{ "EXT_bgra",                                 false,                             true  },
		{ "EXT_blend_color",                          BGFX_CONFIG_RENDERER_OPENGL >= 31, true  },
		{ "EXT_blend_minmax",                         BGFX_CONFIG_RENDERER_OPENGL >= 14, true  },
		{ "EXT_blend_subtract",                       BGFX_CONFIG_RENDERER_OPENGL >= 14, true  },
		{ "EXT_color_buffer_half_float",              false,                             true  }, // GLES2 extension.
		{ "EXT_color_buffer_float",                   false,                             true  }, // GLES2 extension.
		{ "EXT_copy_image",                           false,                             true  }, // GLES2 extension.
		{ "EXT_compressed_ETC1_RGB8_sub_texture",     false,                             true  }, // GLES2 extension.
		{ "EXT_debug_label",                          false,                             true  },
		{ "EXT_debug_marker",                         false,                             true  },
		{ "EXT_debug_tool",                           false,                             true  }, // RenderDoc extension.
		{ "EXT_discard_framebuffer",                  false,                             true  }, // GLES2 extension.
		{ "EXT_disjoint_timer_query",                 false,                             true  }, // GLES2 extension.
		{ "EXT_draw_buffers",                         false,                             true  }, // GLES2 extension.
		{ "EXT_draw_instanced",                       false,                             true  }, // GLES2 extension.
		{ "EXT_memory_object",                        false,                             true  },
		{ "EXT_instanced_arrays",                     false,                             true  }, // GLES2 extension.
		{ "EXT_frag_depth",                           false,                             true  }, // GLES2 extension.
		{ "EXT_framebuffer_blit",                     BGFX_CONFIG_RENDERER_OPENGL >= 30, true  },
		{ "EXT_framebuffer_object",                   BGFX_CONFIG_RENDERER_OPENGL >= 30, true  },
		{ "EXT_framebuffer_sRGB",                     BGFX_CONFIG_RENDERER_OPENGL >= 30, true  },
		{ "EXT_gpu_shader4",                          BGFX_CONFIG_RENDERER_OPENGL >= 31, true  },
		{ "EXT_multi_draw_indirect",                  false,                             true  }, // GLES3.1 extension.
		{ "EXT_occlusion_query_boolean",              false,                             true  }, // GLES2 extension.
		{ "EXT_packed_float",                         BGFX_CONFIG_RENDERER_OPENGL >= 33, true  },
		{ "EXT_read_format_bgra",                     false,                             true  },
		{ "EXT_shader_image_load_store",              false,                             true  },
		{ "EXT_shader_texture_lod",                   false,                             true  }, // GLES2 extension.
		{ "EXT_shadow_samplers",                      false,                             true  },
		{ "EXT_sRGB_write_control",                   false,                             true  }, // GLES2 extension.
		{ "EXT_texture_array",                        BGFX_CONFIG_RENDERER_OPENGL >= 30, true  },
		{ "EXT_texture_compression_dxt1",             false,                             true  },
		{ "EXT_texture_compression_latc",             false,                             true  },
		{ "EXT_texture_compression_rgtc",             BGFX_CONFIG_RENDERER_OPENGL >= 30, true  },
		{ "EXT_texture_compression_s3tc",             false,                             true  },
		{ "EXT_texture_cube_map_array",               false,                             true  }, // GLES3.1 extension.
		{ "EXT_texture_filter_anisotropic",           false,                             true  },
		{ "EXT_texture_format_BGRA8888",              false,                             true  },
		{ "EXT_texture_rg",                           false,                             true  }, // GLES2 extension.
		{ "EXT_texture_shared_exponent",              false,                             true  },
		{ "EXT_texture_snorm",                        BGFX_CONFIG_RENDERER_OPENGL >= 30, true  },
		{ "EXT_texture_sRGB",                         false,                             true  },
		{ "EXT_texture_storage",                      false,                             true  },
		{ "EXT_texture_swizzle",                      false,                             true  },
		{ "EXT_texture_view",                         false,                             true  },
		{ "EXT_texture_type_2_10_10_10_REV",          false,                             true  },
		{ "EXT_timer_query",                          BGFX_CONFIG_RENDERER_OPENGL >= 33, true  },
		{ "EXT_unpack_subimage",                      false,                             true  },
		{ "EXT_sRGB",                                 false,                             true  }, // GLES2 extension.
		{ "EXT_multisampled_render_to_texture",       false,                             true  }, // GLES2 extension.

		{ "GOOGLE_depth_texture",                     false,                             true  },

		{ "IMG_multisampled_render_to_texture",       false,                             true  },
		{ "IMG_read_format",                          false,                             true  },
		{ "IMG_shader_binary",                        false,                             true  },
		{ "IMG_texture_compression_pvrtc",            false,                             true  },
		{ "IMG_texture_compression_pvrtc2",           false,                             true  },
		{ "IMG_texture_format_BGRA8888",              false,                             true  },

		{ "INTEL_fragment_shader_ordering",           false,                             true  },

		{ "KHR_debug",                                BGFX_CONFIG_RENDERER_OPENGL >= 43, true  },
		{ "KHR_no_error",                             false,                             true  },

		{ "MOZ_WEBGL_compressed_texture_s3tc",        false,                             true  },
		{ "MOZ_WEBGL_depth_texture",                  false,                             true  },

		{ "NV_conservative_raster",                   false,                             true  },
		{ "NV_copy_image",                            false,                             true  },
		{ "NV_draw_buffers",                          false,                             true  }, // GLES2 extension.
		{ "NV_draw_instanced",                        false,                             true  }, // GLES2 extension.
		{ "NV_instanced_arrays",                      false,                             true  }, // GLES2 extension.
		{ "NV_occlusion_query",                       false,                             true  },
		{ "NV_texture_border_clamp",                  false,                             true  }, // GLES2 extension.
		{ "NVX_gpu_memory_info",                      false,                             true  },

		{ "OES_copy_image",                           false,                             true  },
		{ "OES_compressed_ETC1_RGB8_texture",         false,                             true  },
		{ "OES_depth24",                              false,                             true  },
		{ "OES_depth32",                              false,                             true  },
		{ "OES_depth_texture",                        false,                             true  },
		{ "OES_element_index_uint",                   false,                             true  },
		{ "OES_fragment_precision_high",              false,                             true  },
		{ "OES_fbo_render_mipmap",                    false,                             true  },
		{ "OES_get_program_binary",                   false,                             true  },
		{ "OES_required_internalformat",              false,                             true  },
		{ "OES_packed_depth_stencil",                 false,                             true  },
		{ "OES_read_format",                          false,                             true  },
		{ "OES_rgb8_rgba8",                           false,                             true  },
		{ "OES_standard_derivatives",                 false,                             true  },
		{ "OES_texture_3D",                           false,                             true  },
		{ "OES_texture_float",                        false,                             true  },
		{ "OES_texture_float_linear",                 false,                             true  },
		{ "OES_texture_npot",                         false,                             true  },
		{ "OES_texture_half_float",                   false,                             true  },
		{ "OES_texture_half_float_linear",            false,                             true  },
		{ "OES_texture_stencil8",                     false,                             true  },
		{ "OES_texture_storage_multisample_2d_array", false,                             true  },
		{ "OES_texture_view",                         false,                             true  },
		{ "OES_vertex_array_object",                  false,                             true  },
		{ "OES_vertex_half_float",                    false,                             true  },
		{ "OES_vertex_type_10_10_10_2",               false,                             true  },

		{ "WEBGL_color_buffer_float",                 false,                             true  },
		{ "WEBGL_compressed_texture_etc1",            false,                             true  },
		{ "WEBGL_compressed_texture_s3tc",            false,                             true  },
		{ "WEBGL_compressed_texture_pvrtc",           false,                             true  },
		{ "WEBGL_depth_texture",                      false,                             true  },
		{ "WEBGL_draw_buffers",                       false,                             true  },

		{ "WEBKIT_EXT_texture_filter_anisotropic",    false,                             true  },
		{ "WEBKIT_WEBGL_compressed_texture_s3tc",     false,                             true  },
		{ "WEBKIT_WEBGL_depth_texture",               false,                             true  },
	};
	static_assert(Extension::Count == BX_COUNTOF(s_extension) );

	static const char* s_ARB_shader_texture_lod[] =
	{
		"texture2DLod",
		"texture2DArrayLod", // BK - interacts with ARB_texture_array.
		"texture2DProjLod",
		"texture2DGrad",
		"texture2DProjGrad",
		"texture3DLod",
		"texture3DProjLod",
		"texture3DGrad",
		"texture3DProjGrad",
		"textureCubeLod",
		"textureCubeGrad",
		"shadow2DLod",
		"shadow2DProjLod",
		NULL
		// "texture1DLod",
		// "texture1DProjLod",
		// "shadow1DLod",
		// "shadow1DProjLod",
	};

	static const char* s_EXT_shader_texture_lod[] =
	{
		"texture2DLod",
		"texture2DProjLod",
		"textureCubeLod",
		"texture2DGrad",
		"texture2DProjGrad",
		"textureCubeGrad",
		NULL
	};

	static const char* s_ARB_shader_viewport_layer_array[] =
	{
		"gl_ViewportIndex",
		"gl_Layer",
		NULL
	};

	static const char* s_EXT_shadow_samplers[] =
	{
		"shadow2D",
		"shadow2DProj",
		NULL
	};

	static const char* s_OES_standard_derivatives[] =
	{
		"dFdx",
		"dFdy",
		"fwidth",
		NULL
	};

	static const char* s_uisamplers[] =
	{
		"isampler2D",
		"usampler2D",
		"isampler3D",
		"usampler3D",
		"isamplerCube",
		"usamplerCube",
		NULL
	};

	static const char* s_uint[] =
	{
		"uint",
		"uvec2",
		"uvec3",
		"uvec4",
		NULL
	};

	static const char* s_texelFetch[] =
	{
		"texture",
		"textureLod",
		"textureGrad",
		"textureProj",
		"textureProjLod",
		"texelFetch",
		"texelFetchOffset",
		NULL
	};

	static const char* s_texture3D[] =
	{
		"sampler3D",
		"sampler3DArray",
		NULL
	};

	static const char* s_textureArray[] =
	{
		"sampler2DArray",
		"sampler2DMSArray",
		"samplerCubeArray",
		"sampler2DArrayShadow",
		NULL
	};

	static const char* s_ARB_texture_multisample[] =
	{
		"sampler2DMS",
		"isampler2DMS",
		"usampler2DMS",
		NULL
	};

	static const char* s_EXT_gpu_shader4[] =
	{
		"gl_VertexID",
		"gl_InstanceID",
		"uint",
		NULL
	};

	static const char* s_ARB_gpu_shader5[] =
	{
		"bitfieldReverse",
		"floatBitsToInt",
		"floatBitsToUint",
		"intBitsToFloat",
		"uintBitsToFloat",
		NULL
	};

	static const char* s_ARB_shading_language_packing[] =
	{
		"packHalf2x16",
		"unpackHalf2x16",
		NULL
	};

	static const char* s_intepolationQualifier[] =
	{
		"flat",
		"smooth",
		"noperspective",
		"centroid",
		NULL
	};

	static void GL_APIENTRY stubVertexAttribDivisor(GLuint /*_index*/, GLuint /*_divisor*/)
	{
	}

	static void GL_APIENTRY stubDrawArraysInstanced(GLenum _mode, GLint _first, GLsizei _count, GLsizei /*_primcount*/)
	{
		GL_CHECK(glDrawArrays(_mode, _first, _count) );
	}

	static void GL_APIENTRY stubDrawElementsInstanced(GLenum _mode, GLsizei _count, GLenum _type, const GLvoid* _indices, GLsizei /*_primcount*/)
	{
		GL_CHECK(glDrawElements(_mode, _count, _type, _indices) );
	}

	static void GL_APIENTRY stubInsertEventMarker(GLsizei /*_length*/, const char* /*_marker*/)
	{
	}

	static void GL_APIENTRY stubPushDebugGroup(GLenum /*_source*/, GLuint /*_id*/, GLsizei /*_length*/, const char* /*_message*/)
	{
	}

	static void GL_APIENTRY stubPopDebugGroup()
	{
	}

	static void GL_APIENTRY stubObjectLabel(GLenum /*_identifier*/, GLuint /*_name*/, GLsizei /*_length*/, const char* /*_label*/)
	{
	}

	static void GL_APIENTRY stubInvalidateFramebuffer(GLenum /*_target*/, GLsizei /*_numAttachments*/, const GLenum* /*_attachments*/)
	{
	}

	static void GL_APIENTRY stubFramebufferTexture(GLenum _target, GLenum _attachment, GLuint _texture, GLint _level)
	{
		GL_CHECK(glFramebufferTextureLayer(_target
			, _attachment
			, _texture
			, _level
			, 0
			) );
	}

	static void GL_APIENTRY stubMultiDrawArraysIndirect(GLenum _mode, const void* _indirect, GLsizei _drawCount, GLsizei _stride)
	{
		const uint8_t* args = (const uint8_t*)_indirect;
		for (GLsizei ii = 0; ii < _drawCount; ++ii)
		{
			GL_CHECK(glDrawArraysIndirect(_mode, (void*)args) );
			args += _stride;
		}
	}

	static void GL_APIENTRY stubMultiDrawElementsIndirect(GLenum _mode, GLenum _type, const void* _indirect, GLsizei _drawCount, GLsizei _stride)
	{
		const uint8_t* args = (const uint8_t*)_indirect;
		for (GLsizei ii = 0; ii < _drawCount; ++ii)
		{
			GL_CHECK(glDrawElementsIndirect(_mode, _type, (void*)args) );
			args += _stride;
		}
	}

	static void GL_APIENTRY stubPolygonMode(GLenum /*_face*/, GLenum /*_mode*/)
	{
	}

	typedef void (*PostSwapBuffersFn)(uint32_t _width, uint32_t _height);

	void flushGlError()
	{
		for (GLenum err = glGetError(); err != 0; err = glGetError() );
	}

	GLenum getGlError()
	{
		GLenum err = glGetError();
		flushGlError();
		return err;
	}

	static const char* getGLString(GLenum _name, GLenum* _error = NULL)
	{
		const char* str = (const char*)glGetString(_name);
		const GLenum error = getGlError();
		if (NULL != _error)
		{
			*_error = error;
		}
		if (NULL != str)
		{
			return str;
		}

		return "<unknown>";
	}

	static uint32_t getGLStringHash(const char* _value)
	{
		if (0 != bx::strCmp(_value, "<unknown>") )
		{
			return bx::hash<bx::HashMurmur2A>(_value, uint32_t(bx::strLen(_value)) );
		}

		return 0;
	}

#if BGFX_USE_EGL || BGFX_USE_WGL
	static bool collectOpenGLStartupInfo(const char* _version, const char* _vendor, const char* _renderer, GLenum _versionError)
	{
		OpenGLStartupInfo& info = openGLStartupInfo();
		bx::strCopy(info.version, BX_COUNTOF(info.version), _version);
		bx::strCopy(info.vendor, BX_COUNTOF(info.vendor), _vendor);
		bx::strCopy(info.renderer, BX_COUNTOF(info.renderer), _renderer);
		const char* digits = _version;
		while ('\0' != *digits && !bx::isNumeric(*digits) )
		{
			++digits;
		}
		int major = 0;
		int minor = 0;
		if (GL_NO_ERROR != _versionError
		||  2 != std::sscanf(digits, "%d.%d", &major, &minor)
		||  major <= 0 || minor < 0)
		{
			recordOpenGLStartupFailure("gl_version", "glGetString(GL_VERSION)", _versionError);
			return false;
		}
		info.api = 0 == bx::strCmp(_version, "OpenGL ES", 9)
			? BGFX_OPENGL_STARTUP_API_ES : BGFX_OPENGL_STARTUP_API_DESKTOP;
		info.major = uint32_t(major);
		info.minor = uint32_t(minor);

		if (major >= 3 && !BX_ENABLED(BX_PLATFORM_EMSCRIPTEN) )
		{
			glGetIntegerv(0x821b /* GL_MAJOR_VERSION */, &major);
			if (const GLenum error = glGetError(); GL_NO_ERROR != error || major < 1)
			{
				recordOpenGLStartupFailure("gl_version", "glGetIntegerv(GL_MAJOR_VERSION)", error);
				return false;
			}
			glGetIntegerv(0x821c /* GL_MINOR_VERSION */, &minor);
			if (const GLenum error = glGetError(); GL_NO_ERROR != error || minor < 0)
			{
				recordOpenGLStartupFailure("gl_version", "glGetIntegerv(GL_MINOR_VERSION)", error);
				return false;
			}
			info.major = uint32_t(major);
			info.minor = uint32_t(minor);
		}

		const uint32_t version = info.major * 10 + info.minor;
		if (BGFX_OPENGL_STARTUP_API_DESKTOP == info.api && version >= 32)
		{
			GLint profile = 0;
			glGetIntegerv(0x9126 /* GL_CONTEXT_PROFILE_MASK */, &profile);
			const GLenum error = glGetError();
			if (GL_NO_ERROR != error)
			{
				recordOpenGLStartupFailure("gl_profile", "glGetIntegerv(GL_CONTEXT_PROFILE_MASK)", error);
				return false;
			}
			info.profileMask = uint32_t(profile);
		}

#if BGFX_CONFIG_RENDERER_OPENGL
		if (BGFX_OPENGL_STARTUP_API_DESKTOP != info.api || version < BGFX_CONFIG_RENDERER_OPENGL
		|| (BGFX_CONFIG_RENDERER_OPENGL >= 32 && 0 == (info.profileMask & 1u /* GL_CONTEXT_CORE_PROFILE_BIT */)))
		{
			recordOpenGLStartupFailure("gl_requirements", "validateDesktopOpenGL", 0);
			return false;
		}
#elif BGFX_CONFIG_RENDERER_OPENGLES
		if (BGFX_OPENGL_STARTUP_API_ES != info.api || version < BGFX_CONFIG_RENDERER_OPENGLES)
		{
			recordOpenGLStartupFailure("gl_requirements", "validateOpenGLES", 0);
			return false;
		}
#endif
		return true;
	}
#endif

	void dumpExtensions(const char* _extensions)
	{
		if (NULL != _extensions)
		{
			char name[1024];
			const char* pos = _extensions;
			const char* end = _extensions + bx::strLen(_extensions);
			while (pos < end)
			{
				uint32_t len;
				bx::StringView space = bx::strFind(pos, ' ');
				if (!space.isEmpty() )
				{
					len = bx::min<uint32_t>(sizeof(name), uint32_t(space.getPtr() - pos) );
				}
				else
				{
					len = bx::min<uint32_t>(sizeof(name), bx::strLen(pos) );
				}

				bx::strCopy(name, BX_COUNTOF(name), pos, len);
				name[len] = '\0';

				BX_TRACE("\t%s", name);

				pos += len+1;
			}
		}
	}

	const char* toString(GLenum _enum)
	{
		switch (_enum)
		{
		case GL_DEBUG_SOURCE_API:               return "API";
		case GL_DEBUG_SOURCE_WINDOW_SYSTEM:     return "WinSys";
		case GL_DEBUG_SOURCE_SHADER_COMPILER:   return "Shader";
		case GL_DEBUG_SOURCE_THIRD_PARTY:       return "3rdparty";
		case GL_DEBUG_SOURCE_APPLICATION:       return "Application";
		case GL_DEBUG_SOURCE_OTHER:             return "Other";
		case GL_DEBUG_TYPE_ERROR:               return "Error";
		case GL_DEBUG_TYPE_DEPRECATED_BEHAVIOR: return "Deprecated behavior";
		case GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR:  return "Undefined behavior";
		case GL_DEBUG_TYPE_PORTABILITY:         return "Portability";
		case GL_DEBUG_TYPE_PERFORMANCE:         return "Performance";
		case GL_DEBUG_TYPE_OTHER:               return "Other";
		case GL_DEBUG_SEVERITY_HIGH:            return "High";
		case GL_DEBUG_SEVERITY_MEDIUM:          return "Medium";
		case GL_DEBUG_SEVERITY_LOW:             return "Low";
		case GL_DEBUG_SEVERITY_NOTIFICATION:    return "SPAM";
		default:
			break;
		}

		return "<unknown>";
	}

	void GL_APIENTRY debugProcCb(GLenum _source, GLenum _type, GLuint _id, GLenum _severity, GLsizei /*_length*/, const GLchar* _message, const void* /*_userParam*/)
	{
		if (GL_DEBUG_SEVERITY_NOTIFICATION != _severity)
		{
			BX_TRACE("src %s, type %s, id %d, severity %s, '%s'"
					, toString(_source)
					, toString(_type)
					, _id
					, toString(_severity)
					, _message
					);
			BX_UNUSED(_source, _type, _id, _severity, _message);
		}
	}

	GLint glGet(GLenum _pname)
	{
		GLint result = 0;
		glGetIntegerv(_pname, &result);
		GLenum err = getGlError();
		BX_WARN(0 == err, "glGetIntegerv(0x%04x, ...) failed with GL error: 0x%04x.", _pname, err);
		return 0 == err ? result : 0;
	}

	static uint64_t s_currentlyEnabledVertexAttribArrays = 0;
	static uint64_t s_vertexAttribArraysPendingDisable   = 0;
	static uint64_t s_vertexAttribArraysPendingEnable    = 0;

	void initLazyEnabledVertexAttributes()
	{
		s_currentlyEnabledVertexAttribArrays = 0;
		s_vertexAttribArraysPendingDisable   = 0;
		s_vertexAttribArraysPendingEnable    = 0;
	}

	void lazyEnableVertexAttribArray(GLuint index)
	{
		if (BX_ENABLED(BX_PLATFORM_EMSCRIPTEN) )
		{
			if (index >= 64)
			{
				// On WebGL platform calling out to WebGL API is detrimental to performance, so optimize
				// out redundant API calls to glEnable/DisableVertexAttribArray.
				GL_CHECK(glEnableVertexAttribArray(index) );
				return;
			}

			const uint64_t mask = UINT64_C(1) << index;
			s_vertexAttribArraysPendingEnable  |=  mask & (~s_currentlyEnabledVertexAttribArrays);
			s_vertexAttribArraysPendingDisable &= ~mask;
		}
		else
		{
			GL_CHECK(glEnableVertexAttribArray(index) );
		}
	}

	void lazyDisableVertexAttribArray(GLuint index)
	{
		if (BX_ENABLED(BX_PLATFORM_EMSCRIPTEN) )
		{
			if (index >= 64)
			{
				// On WebGL platform calling out to WebGL API is detrimental to performance, so optimize
				// out redundant API calls to glEnable/DisableVertexAttribArray.
				GL_CHECK(glDisableVertexAttribArray(index) );
				return;
			}

			const uint64_t mask = UINT64_C(1) << index;
			s_vertexAttribArraysPendingDisable |=  mask & s_currentlyEnabledVertexAttribArrays;
			s_vertexAttribArraysPendingEnable  &= ~mask;
		}
		else
		{
			GL_CHECK(glDisableVertexAttribArray(index) );
		}
	}

	void applyLazyEnabledVertexAttributes()
	{
		if (BX_ENABLED(BX_PLATFORM_EMSCRIPTEN) )
		{
			while (s_vertexAttribArraysPendingDisable)
			{
				uint32_t index = bx::countTrailingZeros(s_vertexAttribArraysPendingDisable);
				uint64_t mask  = ~(UINT64_C(1) << index);
				s_vertexAttribArraysPendingDisable   &= mask;
				s_currentlyEnabledVertexAttribArrays &= mask;
				GL_CHECK(glDisableVertexAttribArray(index) );
			}

			while (s_vertexAttribArraysPendingEnable)
			{
				uint32_t index = bx::countTrailingZeros(s_vertexAttribArraysPendingEnable);
				uint64_t mask  = UINT64_C(1) << index;
				s_vertexAttribArraysPendingEnable    &= ~mask;
				s_currentlyEnabledVertexAttribArrays |= mask;
				GL_CHECK(glEnableVertexAttribArray(index) );
			}
		}
	}

	void setTextureFormat(TextureFormat::Enum _format, GLenum _internalFmt, GLenum _fmt, GLenum _type = GL_ZERO)
	{
		TextureFormatInfo& tfi = s_textureFormat[_format];
		tfi.m_internalFmt = _internalFmt;
		tfi.m_fmt         = _fmt;
		tfi.m_fmtSrgb     = _fmt;
		tfi.m_type        = _type;
	}

	void setTextureFormatSrgb(TextureFormat::Enum _format, GLenum _internalFmtSrgb, GLenum _fmtSrgb)
	{
		TextureFormatInfo& tfi = s_textureFormat[_format];
		tfi.m_internalFmtSrgb = _internalFmtSrgb;
		tfi.m_fmtSrgb = _fmtSrgb;
	}

	static void texSubImage(
		  GLenum _target
		, GLint _level
		, GLint _xoffset
		, GLint _yoffset
		, GLint _zoffset
		, GLsizei _width
		, GLsizei _height
		, GLsizei _depth
		, GLenum _format
		, GLenum _type
		, const GLvoid* _data
	)
	{
		if (NULL == _data)
		{
			return;
		}

		if (_target == GL_TEXTURE_3D
		||  _target == GL_TEXTURE_2D_ARRAY
		||  _target == GL_TEXTURE_CUBE_MAP_ARRAY)
		{
			glTexSubImage3D(
				  _target
				, _level
				, _xoffset
				, _yoffset
				, _zoffset
				, _width
				, _height
				, _depth
				, _format
				, _type
				, _data
				);
		}
		else if (_target == GL_TEXTURE_2D_MULTISAMPLE_ARRAY)
		{
		}
		else
		{
			BX_UNUSED(_zoffset, _depth);
			glTexSubImage2D(
				  _target
				, _level
				, _xoffset
				, _yoffset
				, _width
				, _height
				, _format
				, _type
				, _data
				);
		}
	}

	static void texImage(
		  GLenum _target
		, uint32_t _msaaQuality
		, GLint _level
		, GLint _internalFormat
		, GLsizei _width
		, GLsizei _height
		, GLsizei _depth
		, GLint _border
		, GLenum _format
		, GLenum _type
		, const GLvoid* _data
	)
	{
		if (_target == GL_TEXTURE_3D)
		{
			glTexImage3D(
				  _target
				, _level
				, _internalFormat
				, _width
				, _height
				, _depth
				, _border
				, _format
				, _type
				, _data
				);
		}
		else if (_target == GL_TEXTURE_2D_ARRAY
			 ||  _target == GL_TEXTURE_CUBE_MAP_ARRAY)
		{
			texSubImage(
				  _target
				, _level
				, 0
				, 0
				, _depth
				, _width
				, _height
				, 1
				, _format
				, _type
				, _data
				);
		}
		else if (_target == GL_TEXTURE_2D_MULTISAMPLE_ARRAY)
		{
		}
		else if (_target == GL_TEXTURE_2D_MULTISAMPLE)
		{
			glTexImage2DMultisample(
				  _target
				, _msaaQuality
				, _internalFormat
				, _width
				, _height
				, true
				);
		}
		else
		{
			glTexImage2D(
				  _target
				, _level
				, _internalFormat
				, _width
				, _height
				, _border
				, _format
				, _type
				, _data
				);
		}

		BX_UNUSED(_msaaQuality, _depth, _border, _data);
	}

	static void compressedTexSubImage(
		  GLenum _target
		, GLint _level
		, GLint _xoffset
		, GLint _yoffset
		, GLint _zoffset
		, GLsizei _width
		, GLsizei _height
		, GLsizei _depth
		, GLenum _format
		, GLsizei _imageSize
		, const GLvoid* _data
	)
	{
		if (_target == GL_TEXTURE_3D
		||  _target == GL_TEXTURE_2D_ARRAY)
		{
			glCompressedTexSubImage3D(
				  _target
				, _level
				, _xoffset
				, _yoffset
				, _zoffset
				, _width
				, _height
				, _depth
				, _format
				, _imageSize
				, _data
				);
		}
		else
		{
			BX_UNUSED(_zoffset, _depth);
			glCompressedTexSubImage2D(
				  _target
				, _level
				, _xoffset
				, _yoffset
				, _width
				, _height
				, _format
				, _imageSize
				, _data
				);
		}
	}

	static void compressedTexImage(
		  GLenum _target
		, GLint _level
		, GLenum _internalformat
		, GLsizei _width
		, GLsizei _height
		, GLsizei _depth
		, GLint _border
		, GLsizei _imageSize
		, const GLvoid* _data
	)
	{
		if (_target == GL_TEXTURE_3D)
		{
			glCompressedTexImage3D(
				  _target
				, _level
				, _internalformat
				, _width
				, _height
				, _depth
				, _border
				, _imageSize
				, _data
				);
		}
		else if (_target == GL_TEXTURE_2D_ARRAY
			 ||  _target == GL_TEXTURE_CUBE_MAP_ARRAY)
		{
			compressedTexSubImage(
				  _target
				, _level
				, 0
				, 0
				, _depth
				, _width
				, _height
				, 1
				, _internalformat
				, _imageSize
				, _data
				);
		}
		else if (_target == GL_TEXTURE_2D_MULTISAMPLE_ARRAY)
		{
		}
		else
		{
			BX_UNUSED(_depth);
			glCompressedTexImage2D(
				  _target
				, _level
				, _internalformat
				, _width
				, _height
				, _border
				, _imageSize
				, _data
				);
		}
	}

	GLenum initTestTexture(TextureFormat::Enum _format, bool _srgb, bool _mipmaps, bool _array, GLsizei _dim)
	{
		const TextureFormatInfo& tfi = s_textureFormat[_format];
		GLenum internalFmt = _srgb
			? tfi.m_internalFmtSrgb
			: tfi.m_internalFmt
			;
		GLenum fmt = _srgb
			? tfi.m_fmtSrgb
			: tfi.m_fmt
			;

		GLsizei bpp  = bimg::getBitsPerPixel(bimg::TextureFormat::Enum(_format) );
		GLsizei size = (_dim*_dim*bpp)/8;
		void* data = NULL;

		if (bimg::isDepth(bimg::TextureFormat::Enum(_format) ) )
		{
			_srgb    = false;
			_mipmaps = false;
			_array   = false;
		}
		else
		{
			data = bx::alignPtr(BX_STACK_ALLOC(size+16), 0, 16);
		}

		flushGlError();
		GLenum err = 0;

		const GLenum target = _array
			? GL_TEXTURE_2D_ARRAY
			: GL_TEXTURE_2D
			;

		if (bimg::isCompressed(bimg::TextureFormat::Enum(_format) ) )
		{
			for (uint32_t ii = 0, dim = _dim; ii < (_mipmaps ? 5u : 1u) && 0 == err; ++ii, dim >>= 1)
			{
				dim = bx::max(1, dim);
				uint32_t block = bx::max(4, dim);
				size = (block*block*bpp)/8;
				compressedTexImage(target, ii, internalFmt, dim, dim, 0, 0, size, data);
				err |= getGlError();
			}
		}
		else
		{
			for (uint32_t ii = 0, dim = _dim; ii < (_mipmaps ? 5u : 1u) && 0 == err; ++ii, dim >>= 1)
			{
				dim = bx::max(1, dim);
				size = (dim*dim*bpp)/8;
				texImage(target, 0, ii, internalFmt, dim, dim, 0, 0, fmt, tfi.m_type, data);
				err |= getGlError();
			}
		}

		return err;
	}

#if BX_PLATFORM_EMSCRIPTEN
	static bool isTextureFormatValidPerSpec(
		  TextureFormat::Enum _format
		, bool _srgb
		, bool _mipAutogen
		)
	{
		// Avoid creating test textures for WebGL, that causes error noise in the browser
		// console; instead examine the supported texture formats from the spec.
		EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx = emscripten_webgl_get_current_context();

		EmscriptenWebGLContextAttributes attrs;
		EMSCRIPTEN_CHECK(emscripten_webgl_get_context_attributes(ctx, &attrs) );

		const int glesVersion = attrs.majorVersion + 1;

		switch(_format)
		{
			case TextureFormat::A8:
			case TextureFormat::R8: // Luminance
			case TextureFormat::B5G6R5:
			case TextureFormat::R5G6B5:
			case TextureFormat::BGRA4:
			case TextureFormat::RGBA4:
			case TextureFormat::BGR5A1:
			case TextureFormat::RGB5A1:
				// GLES2 formats without sRGB.
				return !_srgb;

			case TextureFormat::D16:
				// GLES2 formats without sRGB, depth textures do not support mipmaps.
				return !_srgb
					&& !_mipAutogen
					;

			case TextureFormat::R16F:
			case TextureFormat::R32F:
			case TextureFormat::RG8:
			case TextureFormat::RG16F:
			case TextureFormat::RG32F:
			case TextureFormat::RGB10A2:
			case TextureFormat::RG11B10F:
				// GLES3 formats without sRGB
				return !_srgb
					&& glesVersion >= 3
					;

			case TextureFormat::R8I:
			case TextureFormat::R8U:
			case TextureFormat::R16I:
			case TextureFormat::R16U:
			case TextureFormat::R32I:
			case TextureFormat::R32U:
			case TextureFormat::RG8I:
			case TextureFormat::RG8U:
			case TextureFormat::RG16I:
			case TextureFormat::RG16U:
			case TextureFormat::RG32I:
			case TextureFormat::RG32U:
			case TextureFormat::RGB8I:
			case TextureFormat::RGB8U:
			case TextureFormat::RGBA8I:
			case TextureFormat::RGBA8U:
			case TextureFormat::RGBA16I:
			case TextureFormat::RGBA16U:
			case TextureFormat::RGBA32I:
			case TextureFormat::RGBA32U:
			case TextureFormat::D32F:
			case TextureFormat::R8S:
			case TextureFormat::RG8S:
			case TextureFormat::RGB8S:
			case TextureFormat::RGBA8S:
			case TextureFormat::RGB9E5F:
				// GLES3 formats without sRGB that are not texture filterable or color renderable.
				return !_srgb && glesVersion >= 3
					&& !_mipAutogen
					;

			case TextureFormat::D24:
			case TextureFormat::D24S8:
			case TextureFormat::D32:
				// GLES3 formats without sRGB, depth textures do not support mipmaps.
				return !_srgb && !_mipAutogen
					&& (glesVersion >= 3 || emscripten_webgl_enable_extension(ctx, "WEBGL_depth_texture") )
					;

			case TextureFormat::D16F:
			case TextureFormat::D24F:
				// GLES3 depth formats without sRGB, depth textures do not support mipmaps.
				return !_srgb
					&& !_mipAutogen
					&& glesVersion >= 3
					;

			case TextureFormat::RGBA16F:
			case TextureFormat::RGBA32F:
				// GLES3 formats without sRGB
				return !_srgb
					&& (glesVersion >= 3 || emscripten_webgl_enable_extension(ctx, "OES_texture_half_float") )
					;

			case TextureFormat::RGB8:
			case TextureFormat::RGBA8:
				// sRGB formats
				return !_srgb
					|| glesVersion >= 3
					|| emscripten_webgl_enable_extension(ctx, "EXT_sRGB")
					;

			case TextureFormat::BC1:
			case TextureFormat::BC2:
			case TextureFormat::BC3:
				return            emscripten_webgl_enable_extension(ctx, "WEBGL_compressed_texture_s3tc")
					&& (!_srgb || emscripten_webgl_enable_extension(ctx, "WEBGL_compressed_texture_s3tc_srgb") )
					;

			case TextureFormat::PTC12:
			case TextureFormat::PTC14:
			case TextureFormat::PTC12A:
			case TextureFormat::PTC14A:
				return !_srgb
					&& emscripten_webgl_enable_extension(ctx, "WEBGL_compressed_texture_pvrtc")
					;

			case TextureFormat::ETC1:
				return !_srgb
					&& emscripten_webgl_enable_extension(ctx, "WEBGL_compressed_texture_etc1")
					;

			case TextureFormat::ETC2:
			case TextureFormat::ETC2A:
			case TextureFormat::ETC2A1:
				return emscripten_webgl_enable_extension(ctx, "WEBGL_compressed_texture_etc");

			case TextureFormat::ASTC4x4:
			case TextureFormat::ASTC5x5:
			case TextureFormat::ASTC6x6:
			case TextureFormat::ASTC8x5:
			case TextureFormat::ASTC8x6:
			case TextureFormat::ASTC10x5:
				return emscripten_webgl_enable_extension(ctx, "WEBGL_compressed_texture_astc");

			default:
				break;
		}

		return false;
	}
#endif // BX_PLATFORM_EMSCRIPTEN

	static bool isTextureFormatValid(
		  TextureFormat::Enum _format
		, bool _srgb = false
		, bool _mipAutogen = false
		, bool _array = false
		, GLsizei _dim = 16
		)
	{
#if BX_PLATFORM_EMSCRIPTEN
		// On web platform read the validity of textures based on the available GL context and extensions
		// to avoid developer unfriendly console error noise that would come from probing.
		BX_UNUSED(_array, _dim);
		return isTextureFormatValidPerSpec(_format, _srgb, _mipAutogen);
#else
		// On other platforms probe the supported textures.
		const TextureFormatInfo& tfi = s_textureFormat[_format];
		GLenum internalFmt = _srgb
			? tfi.m_internalFmtSrgb
			: tfi.m_internalFmt
			;
		if (GL_ZERO == internalFmt)
		{
			return false;
		}

		const GLenum target = _array
			? GL_TEXTURE_2D_ARRAY
			: GL_TEXTURE_2D
			;

		GLuint id;
		GL_CHECK(glGenTextures(1, &id) );
		GL_CHECK(glBindTexture(target, id) );

		GLenum err = 0;
		if (_array)
		{
			glTexStorage3D(target
				, 1 + GLsizei(bx::ceilLog2( (int32_t)_dim) )
				, internalFmt
				, _dim
				, _dim
				, _dim
				);
			err = getGlError();
		}

		if (0 == err)
		{
			err = initTestTexture(_format, _srgb, _mipAutogen, _array, _dim);
			BX_WARN(0 == err, "TextureFormat::%s %s%s%sis not supported (%x: %s)."
				, getName(_format)
				, _srgb       ? "+sRGB "       : ""
				, _mipAutogen ? "+mipAutoGen " : ""
				, _array      ? "+array "      : ""
				, err
				, glEnumName(err)
				);

			if (0 == err
			&&  _mipAutogen)
			{
				glGenerateMipmap(target);
				err = getGlError();
			}
		}

		GL_CHECK(glDeleteTextures(1, &id) );

		return 0 == err;
#endif
	}

	static bool isImageFormatValid(TextureFormat::Enum _format, GLsizei _dim = 16)
	{
		if (GL_ZERO == s_imageFormat[_format])
		{
			return false;
		}

		GLuint id;
		GL_CHECK(glGenTextures(1, &id) );
		GL_CHECK(glBindTexture(GL_TEXTURE_2D, id) );

		flushGlError();
		GLenum err = 0;

		glTexStorage2D(GL_TEXTURE_2D, 1, s_imageFormat[_format], _dim, _dim);
		err |= getGlError();
		if (0 == err)
		{
			glBindImageTexture(0
				, id
				, 0
				, GL_FALSE
				, 0
				, GL_READ_WRITE
				, s_imageFormat[_format]
				);
			err |= getGlError();
		}

		GL_CHECK(glDeleteTextures(1, &id) );

		return 0 == err;
	}

#if BX_PLATFORM_EMSCRIPTEN
	static bool isFramebufferFormatValidPerSpec(
		  TextureFormat::Enum _format
		, bool _srgb
		, bool _writeOnly
		)
	{
		// Avoid creating test textures for WebGL, that causes error noise in the browser console; instead examine the supported texture formats from the spec.
		EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx = emscripten_webgl_get_current_context();

		EmscriptenWebGLContextAttributes attrs;
		EMSCRIPTEN_CHECK(emscripten_webgl_get_context_attributes(ctx, &attrs) );

		const int glesVersion = attrs.majorVersion + 1;

		switch(_format)
		{
			// GLES2 textures
			case TextureFormat::B5G6R5:
			case TextureFormat::R5G6B5:
			case TextureFormat::BGRA4:
			case TextureFormat::RGBA4:
			case TextureFormat::BGR5A1:
			case TextureFormat::RGB5A1:
			case TextureFormat::D16:
				return !_srgb;

			// GLES2 renderbuffers not a texture in GLES3
			case TextureFormat::D0S8:
				return !_srgb
					&& _writeOnly
					;

			// GLES2 textures that are not renderbuffers
			case TextureFormat::RGB8:
			case TextureFormat::RGBA8:
				return !_srgb
					&& (!_writeOnly || glesVersion >= 3)
					;

			// GLES3 EXT_color_buffer_float renderbuffer formats
			case TextureFormat::R16F:
			case TextureFormat::RG16F:
			case TextureFormat::R32F:
			case TextureFormat::RG32F:
			case TextureFormat::RG11B10F:
				if (_writeOnly)
				{
					return emscripten_webgl_enable_extension(ctx, "EXT_color_buffer_float");
				}

				return !_srgb && glesVersion >= 3;

			// GLES2 float extension:
			case TextureFormat::RGBA16F:
				if (_writeOnly && emscripten_webgl_enable_extension(ctx, "EXT_color_buffer_half_float") )
				{
					return true;
				}
				[[fallthrough]];

			case TextureFormat::RGBA32F:
				if (_writeOnly)
				{
					return emscripten_webgl_enable_extension(ctx, "EXT_color_buffer_float") || emscripten_webgl_enable_extension(ctx, "WEBGL_color_buffer_float");
				}

				// GLES3 formats without sRGB
				return !_srgb
					&& (glesVersion >= 3 || emscripten_webgl_enable_extension(ctx, "OES_texture_half_float") )
					;

			case TextureFormat::D24:
			case TextureFormat::D24S8:
				// GLES3 formats without sRGB, depth textures do not support mipmaps.
				return !_srgb
					&& (glesVersion >= 3 || (!_writeOnly && emscripten_webgl_enable_extension(ctx, "WEBGL_depth_texture") ) )
					;

			case TextureFormat::D32:
				// GLES3 formats without sRGB, depth textures do not support mipmaps.
				return !_srgb
					&& !_writeOnly
					&& (glesVersion >= 3 || emscripten_webgl_enable_extension(ctx, "WEBGL_depth_texture") )
					;

			// GLES3 textures
			case TextureFormat::R8:
			case TextureFormat::RG8:
			case TextureFormat::R8I:
			case TextureFormat::R8U:
			case TextureFormat::R16I:
			case TextureFormat::R16U:
			case TextureFormat::R32I:
			case TextureFormat::R32U:
			case TextureFormat::RG8I:
			case TextureFormat::RG8U:
			case TextureFormat::RGBA8I:
			case TextureFormat::RGBA8U:
			case TextureFormat::RG16I:
			case TextureFormat::RG16U:
			case TextureFormat::RG32I:
			case TextureFormat::RG32U:
			case TextureFormat::RGBA16I:
			case TextureFormat::RGBA16U:
			case TextureFormat::RGBA32I:
			case TextureFormat::RGBA32U:
			case TextureFormat::RGB10A2:
			case TextureFormat::D16F:
			case TextureFormat::D24F:
			case TextureFormat::D32F:
				return !_srgb
					&& glesVersion >= 3
					;

			case TextureFormat::BGRA8:
				return !_srgb
					&& _writeOnly
					&& glesVersion >= 3
					;

			default:
				break;
		}

		return false;
	}
#endif

	static GLenum attachmentFor(TextureFormat::Enum _format)
	{
		if (!bimg::isDepth(bimg::TextureFormat::Enum(_format) ) )
		{
			return GL_COLOR_ATTACHMENT0;
		}

		const bimg::ImageBlockInfo& info = bimg::getBlockInfo(bimg::TextureFormat::Enum(_format) );

		if (0 == info.depthBits)
		{
			return GL_STENCIL_ATTACHMENT;
		}

		if (0 == info.stencilBits)
		{
			return GL_DEPTH_ATTACHMENT;
		}

		return GL_DEPTH_STENCIL_ATTACHMENT;
	}

	static bool isFramebufferFormatValid(
		  TextureFormat::Enum _format
		, bool _srgb = false
		, bool _writeOnly = false
		, GLsizei _dim = 16
		)
	{
#if BX_PLATFORM_EMSCRIPTEN
		// On web platform read the validity of framebuffers based on the available GL context and extensions
		// to avoid developer unfriendly console error noise that would come from probing.
		BX_UNUSED(_dim);
		return isFramebufferFormatValidPerSpec(_format, _srgb, _writeOnly);
#else
		// On other platforms probe the supported textures.
		const TextureFormatInfo& tfi = s_textureFormat[_format];
		GLenum internalFmt = _srgb
			? tfi.m_internalFmtSrgb
			: tfi.m_internalFmt
			;
		if (GL_ZERO == internalFmt)
		{
			return false;
		}

		if (_writeOnly)
		{
			GLuint rbo;
			glGenRenderbuffers(1, &rbo);
			glBindRenderbuffer(GL_RENDERBUFFER, rbo);

			glRenderbufferStorage(GL_RENDERBUFFER
				, s_rboFormat[_format]
				, _dim
				, _dim
				);

			GLenum err = getGlError();

			if (0 == err)
			{
				GLuint fbo;
				glGenFramebuffers(1, &fbo);
				glBindFramebuffer(GL_FRAMEBUFFER, fbo);

				glFramebufferRenderbuffer(GL_FRAMEBUFFER
					, attachmentFor(_format)
					, GL_RENDERBUFFER
					, rbo
					);

				err = getGlError();

				if (0 == err
				&&  GL_FRAMEBUFFER_COMPLETE != glCheckFramebufferStatus(GL_FRAMEBUFFER) )
				{
					err = GL_INVALID_OPERATION;
				}

				glBindFramebuffer(GL_FRAMEBUFFER, 0);
				glDeleteFramebuffers(1, &fbo);

				getGlError();
			}

			glBindRenderbuffer(GL_RENDERBUFFER, 0);
			glDeleteRenderbuffers(1, &rbo);

			return 0 == err;
		}

		GLuint fbo;
		GL_CHECK(glGenFramebuffers(1, &fbo) );
		GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, fbo) );

		GLuint id;
		GL_CHECK(glGenTextures(1, &id) );
		GL_CHECK(glBindTexture(GL_TEXTURE_2D, id) );

		GLenum err = initTestTexture(_format, _srgb, false, false, _dim);

		const GLenum attachment = attachmentFor(_format);

		glFramebufferTexture2D(GL_FRAMEBUFFER
				, attachment
				, GL_TEXTURE_2D
				, id
				, 0
				);
		err = getGlError();

		if (0 == err)
		{
			err = glCheckFramebufferStatus(GL_FRAMEBUFFER);
		}

		GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, 0) );
		GL_CHECK(glDeleteFramebuffers(1, &fbo) );

		GL_CHECK(glDeleteTextures(1, &id) );

		return GL_FRAMEBUFFER_COMPLETE == err;
#endif
	}

	static void getFilters(uint32_t _flags, bool _hasMips, GLenum& _magFilter, GLenum& _minFilter)
	{
		const uint32_t mag = (_flags&BGFX_SAMPLER_MAG_MASK)>>BGFX_SAMPLER_MAG_SHIFT;
		const uint32_t min = (_flags&BGFX_SAMPLER_MIN_MASK)>>BGFX_SAMPLER_MIN_SHIFT;
		const uint32_t mip = (_flags&BGFX_SAMPLER_MIP_MASK)>>BGFX_SAMPLER_MIP_SHIFT;
		_magFilter = s_textureFilterMag[mag];
		_minFilter = s_textureFilterMin[min][_hasMips ? mip+1 : 0];
	}

	void updateExtension(const bx::StringView& _name)
	{
		bx::StringView ext(_name);
		if (0 == bx::strCmp(ext, "GL_", 3) ) // skip GL_
		{
			ext.set(ext.getPtr()+3, ext.getTerm() );
		}

		bool supported = false;
		for (uint32_t ii = 0; ii < Extension::Count; ++ii)
		{
			Extension& extension = s_extension[ii];
			if (!extension.m_supported
			&&  extension.m_initialize)
			{
				if (0 == bx::strCmp(ext, extension.m_name) )
				{
#if BX_PLATFORM_EMSCRIPTEN
					EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx = emscripten_webgl_get_current_context();
					supported = emscripten_webgl_enable_extension(ctx, extension.m_name);
#else
					supported = true;
#endif
					extension.m_supported = supported;
					break;
				}
			}
		}

		BX_TRACE("GL_EXTENSION %s: %.*s", supported ? " (supported)" : "", _name.getLength(), _name.getPtr() );
		BX_UNUSED(supported);
	}

	struct VendorId
	{
		const char* name;
		uint16_t id;
	};

	static const VendorId s_vendorIds[] =
	{
		{ "NVIDIA Corporation",           BGFX_PCI_ID_NVIDIA },
		{ "Advanced Micro Devices, Inc.", BGFX_PCI_ID_AMD    },
		{ "Intel",                        BGFX_PCI_ID_INTEL  },
		{ "ATI Technologies Inc.",        BGFX_PCI_ID_AMD    },
		{ "ARM",                          BGFX_PCI_ID_ARM    },
	};

	struct Workaround
	{
		void reset()
		{
			m_detachShader = true;
		}

		bool m_detachShader;
	};

	struct RendererContextGL : public RendererContextI
	{
		RendererContextGL()
			: m_numWindows(1)
			, m_rtMsaa(false)
			, m_fbDiscard(BGFX_CLEAR_NONE)
			, m_capture(NULL)
			, m_captureSize(0)
			, m_maxAnisotropy(0.0f)
			, m_maxAnisotropyDefault(0.0f)
			, m_maxMsaa(0)
			, m_vao(0)
			, m_blitSupported(false)
			, m_blitFboSupported(false)
			, m_textureViewSupported(false)
			, m_depthStencilTexturingSupported(false)
			, m_readBackSupported(BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) )
			, m_readBackFboSupported(false)
			, m_vaoSupport(false)
			, m_samplerObjectSupport(false)
			, m_shadowSamplersSupport(false)
			, m_srgbWriteControlSupport(BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) )
			, m_borderColorSupport(BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) )
			, m_programBinarySupport(false)
			, m_textureSwizzleSupport(false)
			, m_depthTextureSupport(false)
			, m_timerQuerySupport(false)
			, m_occlusionQuerySupport(false)
			, m_atocSupport(false)
			, m_conservativeRasterSupport(false)
			, m_flip(false)
			, m_hash( (BX_PLATFORM_WINDOWS<<1) | BX_ARCH_64BIT)
			, m_backBufferFbo(0)
			, m_msaaBackBufferFbo(0)
			, m_msaaBlitProgram(0)
			, m_clearQuadColor(BGFX_INVALID_HANDLE)
			, m_clearQuadDepth(BGFX_INVALID_HANDLE)
		{
			bx::memSet(m_msaaBackBufferRbos, 0, sizeof(m_msaaBackBufferRbos) );
		}

		~RendererContextGL()
		{
		}

		bool init(const Init& _init)
		{
			struct ErrorState
			{
				enum Enum
				{
					Default,
				};
			};

			ErrorState::Enum errorState = ErrorState::Default;

			initLazyEnabledVertexAttributes();

			if (_init.debug
			||  _init.profile)
			{
				m_renderdocdll = loadRenderDoc();
			}

			m_fbh = BGFX_INVALID_HANDLE;
			OpenGLStartupInfo& startup = openGLStartupInfo();
			const uint32_t attempt = startup.attempt;
			startup = {};
			startup.attempt = attempt;
			bx::memSet(m_uniforms, 0, sizeof(m_uniforms) );
			bx::memSet(&m_resolution, 0, sizeof(m_resolution) );

			setRenderContextSize(_init.resolution);
			if (BGFX_OPENGL_STARTUP_FAILED == startup.state || !m_glctx.isValid() )
			{
				recordOpenGLStartupFailure("gl_context", "GlContext::create", 0);
				// Native create has already rolled back a partial initialization.
				unloadRenderDoc(m_renderdocdll);
				return false;
			}

			m_vendor      = getGLString(GL_VENDOR);
			m_renderer    = getGLString(GL_RENDERER);
			GLenum versionError = GL_NO_ERROR;
			m_version     = getGLString(GL_VERSION, &versionError);
			m_glslVersion = getGLString(GL_SHADING_LANGUAGE_VERSION);
#if BGFX_USE_EGL || BGFX_USE_WGL
			if (!collectOpenGLStartupInfo(m_version, m_vendor, m_renderer, versionError) )
			{
				m_glctx.destroy();
				unloadRenderDoc(m_renderdocdll);
				return false;
			}
#endif

			{
				if (BX_ENABLED(BX_PLATFORM_EMSCRIPTEN) )
				{
					int32_t majorGlVersion = 0;
					int32_t minorGlVersion = 0;
					const char* version = m_version;

					while (*version && !bx::isNumeric(*version) )
					{
						++version;
					}

					bx::fromString(&majorGlVersion, version);
					bx::fromString(&minorGlVersion, version + 2);
					int32_t glVersion = majorGlVersion*10 + minorGlVersion;

					BX_TRACE("WebGL context version %d (%d.%d).", glVersion, majorGlVersion, minorGlVersion);

					m_gles3 = glVersion >= 30;
				}
				else
				{
					m_gles3 = BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGLES >= 30);
				}
			}

			for (uint32_t ii = 0; ii < BX_COUNTOF(s_vendorIds); ++ii)
			{
				const VendorId& vendorId = s_vendorIds[ii];
				if (0 == bx::strCmp(vendorId.name, m_vendor, bx::strLen(vendorId.name) ) )
				{
					g_caps.vendorId = vendorId.id;
					break;
				}
			}

			m_workaround.reset();

			GLint numCmpFormats = 0;
			GL_CHECK(glGetIntegerv(GL_NUM_COMPRESSED_TEXTURE_FORMATS, &numCmpFormats) );
			BX_TRACE("GL_NUM_COMPRESSED_TEXTURE_FORMATS %d", numCmpFormats);

			GLint* cmpFormat = NULL;

			if (0 < numCmpFormats)
			{
				numCmpFormats = numCmpFormats > 256 ? 256 : numCmpFormats;
				cmpFormat = (GLint*)BX_STACK_ALLOC(sizeof(GLint)*numCmpFormats);
				GL_CHECK(glGetIntegerv(GL_COMPRESSED_TEXTURE_FORMATS, cmpFormat) );

				for (GLint ii = 0; ii < numCmpFormats; ++ii)
				{
					GLint internalFmt = cmpFormat[ii];
					uint32_t fmt = uint32_t(TextureFormat::Unknown);
					for (uint32_t jj = 0; jj < fmt; ++jj)
					{
						if (s_textureFormat[jj].m_internalFmt == (GLenum)internalFmt)
						{
							s_textureFormat[jj].m_supported = true;
							fmt = jj;
						}
					}

					BX_TRACE("  %3d: %8x %s", ii, internalFmt, getName( (TextureFormat::Enum)fmt) );
				}
			}

			if (BX_ENABLED(BGFX_CONFIG_DEBUG) )
			{
#define GL_GET(_pname, _min) BX_TRACE("  " #_pname " %d (min: %d)", glGet(_pname), _min)
				BX_TRACE("Defaults:");
#if BGFX_CONFIG_RENDERER_OPENGL >= 41 || BGFX_CONFIG_RENDERER_OPENGLES
				GL_GET(GL_MAX_FRAGMENT_UNIFORM_VECTORS, 16);
				GL_GET(GL_MAX_VERTEX_UNIFORM_VECTORS, 128);
				GL_GET(GL_MAX_VARYING_VECTORS, 8);
#else
				GL_GET(GL_MAX_FRAGMENT_UNIFORM_COMPONENTS, 16 * 4);
				GL_GET(GL_MAX_VERTEX_UNIFORM_COMPONENTS, 128 * 4);
				GL_GET(GL_MAX_VARYING_FLOATS, 8 * 4);
#endif // BGFX_CONFIG_RENDERER_OPENGL >= 41 || BGFX_CONFIG_RENDERER_OPENGLES
				GL_GET(GL_MAX_VERTEX_ATTRIBS, 8);
				GL_GET(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, 8);
				GL_GET(GL_MAX_CUBE_MAP_TEXTURE_SIZE, 16);
				GL_GET(GL_MAX_TEXTURE_IMAGE_UNITS, 8);
				GL_GET(GL_MAX_TEXTURE_SIZE, 64);
				GL_GET(GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS, 0);
				GL_GET(GL_MAX_RENDERBUFFER_SIZE, 1);
				GL_GET(GL_MAX_COLOR_ATTACHMENTS, 1);
				GL_GET(GL_MAX_DRAW_BUFFERS, 1);

#undef GL_GET

				BX_TRACE("      Vendor: %s", m_vendor);
				BX_TRACE("    Renderer: %s", m_renderer);
				BX_TRACE("     Version: %s", m_version);
				BX_TRACE("GLSL version: %s", m_glslVersion);
			}

			// Initial binary shader hash depends on driver version.
			m_hash = ( (BX_PLATFORM_WINDOWS<<1) | BX_ARCH_64BIT)
				^ (uint64_t(getGLStringHash(m_vendor  ) )<<32)
				^ (uint64_t(getGLStringHash(m_renderer) )<<0 )
				^ (uint64_t(getGLStringHash(m_version ) )<<16)
				;

			if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGLES >= 31)
			&&  0 == bx::strCmp(m_vendor, "Imagination Technologies")
			&&  !bx::strFind(m_version, "(SDK 3.5@3510720)").isEmpty() )
			{
				// Skip initializing extensions that are broken in emulator.
				s_extension[Extension::ARB_program_interface_query     ].m_initialize =
				s_extension[Extension::ARB_shader_storage_buffer_object].m_initialize = false;
			}

			if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGLES)
			&&  0 == bx::strCmp(m_vendor, "Imagination Technologies")
			&&  !bx::strFind(m_version, "1.8@905891").isEmpty() )
			{
				m_workaround.m_detachShader = false;
			}

			if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGLES)
			&&  !bx::strFind(m_version, "ANGLE").isEmpty() )
			{
				// Extension reports it exist, but it's broken.
				s_extension[Extension::KHR_debug].m_initialize = false;
			}

			if (BX_ENABLED(BGFX_CONFIG_RENDERER_USE_EXTENSIONS) )
			{
				const char* extensions = (const char*)glGetString(GL_EXTENSIONS);
				getGlError(); // ignore error if glGetString returns NULL.
				if (NULL != extensions)
				{
					bx::StringView ext(extensions);

					while (!ext.isEmpty() )
					{
						const bx::StringView space = bx::strFind(ext, ' ');
						const bx::StringView token = bx::StringView(ext.getPtr(), space.getPtr() );
						updateExtension(token);

						ext.set(space.getPtr() + (space.isEmpty() ? 0 : 1), ext.getTerm() );
					}
				}
				else if (NULL != glGetStringi)
				{
					GLint numExtensions = 0;
					glGetIntegerv(GL_NUM_EXTENSIONS, &numExtensions);
					getGlError(); // ignore error if glGetIntegerv returns NULL.

					for (GLint index = 0; index < numExtensions; ++index)
					{
						const char* name = (const char*)glGetStringi(GL_EXTENSIONS, index);
						updateExtension(name);
					}
				}

				BX_TRACE("Supported extensions:");
				for (uint32_t ii = 0; ii < Extension::Count; ++ii)
				{
					if (s_extension[ii].m_supported)
					{
						BX_TRACE("\t%2d: %s", ii, s_extension[ii].m_name);
					}
				}
			}

#if BGFX_USE_GL_DYNAMIC_LIB
			if (s_extension[Extension::EXT_memory_object].m_supported && NULL != glGetUnsignedBytei_vEXT)
			{
				glGetUnsignedBytei_vEXT(0x9597 /* GL_DEVICE_UUID_EXT */, 0, startup.deviceUuid);
				startup.hasDeviceUuid = GL_NO_ERROR == glGetError();
			}
#endif

			if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL)
			&&  !s_extension[Extension::ARB_framebuffer_object].m_supported)
			{
				BX_TRACE("Init error: ARB_framebuffer_object not supported.");
				recordOpenGLStartupFailure("gl_capabilities", "GL_ARB_framebuffer_object", 0);
				goto error;
			}

			{
				// Allow all texture filters.
				bx::memSet(s_textureFilter, true, BX_COUNTOF(s_textureFilter) );

				bool bc123Supported = 0
					|| s_extension[Extension::EXT_texture_compression_s3tc        ].m_supported
					|| s_extension[Extension::MOZ_WEBGL_compressed_texture_s3tc   ].m_supported
					|| s_extension[Extension::WEBGL_compressed_texture_s3tc       ].m_supported
					|| s_extension[Extension::WEBKIT_WEBGL_compressed_texture_s3tc].m_supported
					;
				s_textureFormat[TextureFormat::BC1].m_supported |= bc123Supported
					|| s_extension[Extension::ANGLE_texture_compression_dxt1].m_supported
					|| s_extension[Extension::EXT_texture_compression_dxt1  ].m_supported
					;

				if (!s_textureFormat[TextureFormat::BC1].m_supported
				&& ( s_textureFormat[TextureFormat::BC2].m_supported || s_textureFormat[TextureFormat::BC3].m_supported) )
				{
					// If RGBA_S3TC_DXT1 is not supported, maybe RGB_S3TC_DXT1 is?
					for (GLint ii = 0; ii < numCmpFormats; ++ii)
					{
						if (GL_COMPRESSED_RGB_S3TC_DXT1_EXT == cmpFormat[ii])
						{
							setTextureFormat(TextureFormat::BC1, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, GL_COMPRESSED_RGB_S3TC_DXT1_EXT);
							s_textureFormat[TextureFormat::BC1].m_supported   = true;
							break;
						}
					}
				}

				s_textureFormat[TextureFormat::BC2].m_supported |= bc123Supported
					|| s_extension[Extension::ANGLE_texture_compression_dxt3   ].m_supported
					|| s_extension[Extension::CHROMIUM_texture_compression_dxt3].m_supported
					;

				s_textureFormat[TextureFormat::BC3].m_supported |= bc123Supported
					|| s_extension[Extension::ANGLE_texture_compression_dxt5   ].m_supported
					|| s_extension[Extension::CHROMIUM_texture_compression_dxt5].m_supported
					;

				if (s_extension[Extension::EXT_texture_compression_latc].m_supported)
				{
					setTextureFormat(TextureFormat::BC4, GL_COMPRESSED_LUMINANCE_LATC1_EXT,       GL_COMPRESSED_LUMINANCE_LATC1_EXT);
					setTextureFormat(TextureFormat::BC5, GL_COMPRESSED_LUMINANCE_ALPHA_LATC2_EXT, GL_COMPRESSED_LUMINANCE_ALPHA_LATC2_EXT);
				}

				if (s_extension[Extension::ARB_texture_compression_rgtc].m_supported
				||  s_extension[Extension::EXT_texture_compression_rgtc].m_supported)
				{
					setTextureFormat(TextureFormat::BC4, GL_COMPRESSED_RED_RGTC1, GL_COMPRESSED_RED_RGTC1);
					setTextureFormat(TextureFormat::BC5, GL_COMPRESSED_RG_RGTC2,  GL_COMPRESSED_RG_RGTC2);
				}

				bool etc1Supported = 0
					|| s_extension[Extension::OES_compressed_ETC1_RGB8_texture].m_supported
					|| s_extension[Extension::WEBGL_compressed_texture_etc1   ].m_supported
					;
				s_textureFormat[TextureFormat::ETC1].m_supported |= etc1Supported;

				bool etc2Supported = !!(BGFX_CONFIG_RENDERER_OPENGLES >= 30)
					|| s_extension[Extension::ARB_ES3_compatibility].m_supported
					;
				s_textureFormat[TextureFormat::ETC2  ].m_supported |= etc2Supported;
				s_textureFormat[TextureFormat::ETC2A ].m_supported |= etc2Supported;
				s_textureFormat[TextureFormat::ETC2A1].m_supported |= etc2Supported;

				if (!s_textureFormat[TextureFormat::ETC1].m_supported
				&&   s_textureFormat[TextureFormat::ETC2].m_supported)
				{
					// When ETC2 is supported override ETC1 texture format settings.
					s_textureFormat[TextureFormat::ETC1].m_internalFmt = GL_COMPRESSED_RGB8_ETC2;
					s_textureFormat[TextureFormat::ETC1].m_fmt         = GL_COMPRESSED_RGB8_ETC2;
					s_textureFormat[TextureFormat::ETC1].m_supported   = true;
				}

				bool ptc1Supported = 0
					|| s_extension[Extension::IMG_texture_compression_pvrtc ].m_supported
					|| s_extension[Extension::WEBGL_compressed_texture_pvrtc].m_supported
					;
				s_textureFormat[TextureFormat::PTC12 ].m_supported |= ptc1Supported;
				s_textureFormat[TextureFormat::PTC14 ].m_supported |= ptc1Supported;
				s_textureFormat[TextureFormat::PTC12A].m_supported |= ptc1Supported;
				s_textureFormat[TextureFormat::PTC14A].m_supported |= ptc1Supported;

				bool ptc2Supported = s_extension[Extension::IMG_texture_compression_pvrtc2].m_supported;
				s_textureFormat[TextureFormat::PTC22].m_supported |= ptc2Supported;
				s_textureFormat[TextureFormat::PTC24].m_supported |= ptc2Supported;

				if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGLES) )
				{
					if (m_gles3)
					{
						setTextureFormat(TextureFormat::R16F,    GL_R16F,    GL_RED,  0x140B /* == GL_HALF_FLOAT, but bgfx overwrites it globally with GL_HALF_FLOAT_OES */);
						setTextureFormat(TextureFormat::RG16F,   GL_RG16F,   GL_RG,   0x140B /* == GL_HALF_FLOAT, but bgfx overwrites it globally with GL_HALF_FLOAT_OES */);
						setTextureFormat(TextureFormat::RGBA16F, GL_RGBA16F, GL_RGBA, 0x140B /* == GL_HALF_FLOAT, but bgfx overwrites it globally with GL_HALF_FLOAT_OES */);
					}
					else
					{
						setTextureFormat(TextureFormat::RGBA16F, GL_RGBA, GL_RGBA, GL_HALF_FLOAT); // Note: this is actually GL_HALF_FLOAT_OES and not GL_HALF_FLOAT if compiling for GLES target.
						setTextureFormat(TextureFormat::RGBA32F, GL_RGBA, GL_RGBA, GL_FLOAT);
						// internalFormat and format must match:
						// https://www.khronos.org/opengles/sdk/docs/man/xhtml/glTexImage2D.xml
						setTextureFormat(TextureFormat::RGBA8,  GL_RGBA, GL_RGBA, GL_UNSIGNED_BYTE);
						setTextureFormat(TextureFormat::B5G6R5, GL_RGB,  GL_RGB,  GL_UNSIGNED_SHORT_5_6_5_REV);
						setTextureFormat(TextureFormat::R5G6B5, GL_RGB,  GL_RGB,  GL_UNSIGNED_SHORT_5_6_5_REV);
						setTextureFormat(TextureFormat::BGRA4,  GL_BGRA, GL_BGRA, GL_UNSIGNED_SHORT_4_4_4_4_REV);
						setTextureFormat(TextureFormat::RGBA4,  GL_RGBA, GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4_REV);
						setTextureFormat(TextureFormat::BGR5A1, GL_BGRA, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV);
						setTextureFormat(TextureFormat::RGB5A1, GL_RGBA, GL_RGBA, GL_UNSIGNED_SHORT_1_5_5_5_REV);

						if (s_extension[Extension::EXT_sRGB].m_supported)
						{
							setTextureFormatSrgb(TextureFormat::RGBA8, GL_SRGB_ALPHA_EXT, GL_SRGB_ALPHA_EXT);
							setTextureFormatSrgb(TextureFormat::RGB8, GL_SRGB_EXT, GL_SRGB_EXT);
						}

						if (s_extension[Extension::EXT_texture_swizzle].m_supported)
						{
							s_textureFormat[TextureFormat::R5G6B5].m_mapping[0] = GL_BLUE;
							s_textureFormat[TextureFormat::R5G6B5].m_mapping[2] = GL_RED;
						}

						if (s_extension[Extension::OES_texture_half_float].m_supported
						||  s_extension[Extension::OES_texture_float     ].m_supported)
						{
							// https://www.khronos.org/registry/gles/extensions/OES/OES_texture_float.txt
							// When half/float is available via extensions texture will be marked as
							// incomplete if it uses anything other than nearest filter.
							const bool linear16F = s_extension[Extension::OES_texture_half_float_linear].m_supported;
							const bool linear32F = s_extension[Extension::OES_texture_float_linear     ].m_supported;

							s_textureFilter[TextureFormat::R16F]    = linear16F;
							s_textureFilter[TextureFormat::RG16F]   = linear16F;
							s_textureFilter[TextureFormat::RGBA16F] = linear16F;
							s_textureFilter[TextureFormat::R32F]    = linear32F;
							s_textureFilter[TextureFormat::RG32F]   = linear32F;
							s_textureFilter[TextureFormat::RGBA32F] = linear32F;
						}
					}

					if (BX_ENABLED(BX_PLATFORM_EMSCRIPTEN)
						&& (s_extension[Extension::WEBGL_depth_texture].m_supported
						|| s_extension[Extension::MOZ_WEBGL_depth_texture].m_supported
						|| s_extension[Extension::WEBKIT_WEBGL_depth_texture].m_supported) )
					{
						setTextureFormat(TextureFormat::D16,   GL_DEPTH_COMPONENT, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT);
						setTextureFormat(TextureFormat::D24,   GL_DEPTH_COMPONENT, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT); // N.b. OpenGL ES does not guarantee that there are 24 bits available here, could be 16. See https://www.khronos.org/registry/webgl/extensions/WEBGL_depth_texture/
						setTextureFormat(TextureFormat::D32,   GL_DEPTH_COMPONENT, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT); // N.b. same as above.
						setTextureFormat(TextureFormat::D24S8, GL_DEPTH_STENCIL,   GL_DEPTH_STENCIL,   GL_UNSIGNED_INT_24_8);
					}

					// OpenGL ES 3.0 depth formats.
					if (m_gles3)
					{
						setTextureFormat(TextureFormat::D16,   GL_DEPTH_COMPONENT16,  GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT);
						setTextureFormat(TextureFormat::D24,   GL_DEPTH_COMPONENT24,  GL_DEPTH_COMPONENT, GL_UNSIGNED_INT);
						setTextureFormat(TextureFormat::D32,   GL_DEPTH_COMPONENT24,  GL_DEPTH_COMPONENT, GL_UNSIGNED_INT);
						setTextureFormat(TextureFormat::D24S8, GL_DEPTH24_STENCIL8,   GL_DEPTH_STENCIL,   GL_UNSIGNED_INT_24_8);
						setTextureFormat(TextureFormat::D16F,  GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT); // GLES 3.0 does not have D16F, overshoot to D32F
						setTextureFormat(TextureFormat::D24F,  GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT); // GLES 3.0 does not have D24F, overshoot to D32F
						setTextureFormat(TextureFormat::D32F,  GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT);
						setTextureFormat(TextureFormat::D0S8,  GL_STENCIL_INDEX8, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE); // Only works as renderbuffer, not as texture
					}
				}
				else
				{
					setTextureFormat(TextureFormat::R5G6B5, GL_BGR,  GL_BGR,  GL_UNSIGNED_SHORT_5_6_5);
					setTextureFormatSrgb(TextureFormat::R5G6B5, GL_ZERO,  GL_BGR);
				}

				if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL)
				||  m_gles3)
				{
					setTextureFormat(TextureFormat::R8I,     GL_R8I,      GL_RED_INTEGER,  GL_BYTE);
					setTextureFormat(TextureFormat::R8U,     GL_R8UI,     GL_RED_INTEGER,  GL_UNSIGNED_BYTE);
					setTextureFormat(TextureFormat::R16I,    GL_R16I,     GL_RED_INTEGER,  GL_SHORT);
					setTextureFormat(TextureFormat::R16U,    GL_R16UI,    GL_RED_INTEGER,  GL_UNSIGNED_SHORT);
	//				setTextureFormat(TextureFormat::RG16,    GL_RG16UI,   GL_RG_INTEGER,   GL_UNSIGNED_SHORT);
	//				setTextureFormat(TextureFormat::RGBA16,  GL_RGBA16UI, GL_RGBA_INTEGER, GL_UNSIGNED_SHORT);
					setTextureFormat(TextureFormat::R32U,    GL_R32UI,    GL_RED_INTEGER,  GL_UNSIGNED_INT);
					setTextureFormat(TextureFormat::RG32U,   GL_RG32UI,   GL_RG_INTEGER,   GL_UNSIGNED_INT);
					setTextureFormat(TextureFormat::RGBA32U, GL_RGBA32UI, GL_RGBA_INTEGER, GL_UNSIGNED_INT);
				}

				if (s_extension[Extension::EXT_texture_format_BGRA8888  ].m_supported
				||  s_extension[Extension::EXT_bgra                     ].m_supported
				||  s_extension[Extension::IMG_texture_format_BGRA8888  ].m_supported
				||  s_extension[Extension::APPLE_texture_format_BGRA8888].m_supported)
				{
					if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) )
					{
						m_readPixelsFmt = GL_BGRA;
					}

					// Mixing GLES and GL extensions here. OpenGL EXT_bgra and
					// APPLE_texture_format_BGRA8888 wants
					// format to be BGRA but internal format to stay RGBA, but
					// EXT_texture_format_BGRA8888 wants both format and internal
					// format to be BGRA.
					//
					// Reference(s):
					// - https://web.archive.org/web/20181126035829/https://www.khronos.org/registry/OpenGL/extensions/EXT/EXT_texture_format_BGRA8888.txt
					// - https://web.archive.org/web/20181126035841/https://www.khronos.org/registry/OpenGL/extensions/EXT/EXT_bgra.txt
					// - https://web.archive.org/web/20181126035851/https://www.khronos.org/registry/OpenGL/extensions/APPLE/APPLE_texture_format_BGRA8888.txt
					//
					if (!s_extension[Extension::EXT_bgra                     ].m_supported
					&&  !s_extension[Extension::APPLE_texture_format_BGRA8888].m_supported)
					{
						s_textureFormat[TextureFormat::BGRA8].m_internalFmt = GL_BGRA;
					}

					if (!isTextureFormatValid(TextureFormat::BGRA8) )
					{
						// Revert back to RGBA if texture can't be created.
						setTextureFormat(TextureFormat::BGRA8, GL_RGBA, GL_BGRA, GL_UNSIGNED_BYTE);
					}
				}

				if (BX_ENABLED(BX_PLATFORM_EMSCRIPTEN) )
				{
					// OpenGL ES does not have reversed BGRA4 and BGR5A1 support.
					setTextureFormat(TextureFormat::BGRA4,  GL_RGBA, GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4);
					setTextureFormat(TextureFormat::RGBA4,  GL_RGBA, GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4);
					setTextureFormat(TextureFormat::BGR5A1, GL_RGBA, GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1);
					setTextureFormat(TextureFormat::RGB5A1, GL_RGBA, GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1);
					setTextureFormat(TextureFormat::B5G6R5, GL_RGB,  GL_RGB,  GL_UNSIGNED_SHORT_5_6_5);
					setTextureFormat(TextureFormat::R5G6B5, GL_RGB,  GL_RGB,  GL_UNSIGNED_SHORT_5_6_5);

					if (!m_gles3)
					{
						// OpenGL ES 2.0 uses unsized internal formats.
						s_textureFormat[TextureFormat::RGB8].m_internalFmt = GL_RGB;

						// OpenGL ES 2.0 does not have R8 texture format, only L8. Open GL ES 2.0 extension https://www.khronos.org/registry/OpenGL/extensions/EXT/EXT_texture_rg.txt
						// adds support for R8 to GLES 2.0 core contexts. For those use L8 instead.
						if (!s_extension[Extension::EXT_texture_rg].m_supported)
						{
							s_textureFormat[TextureFormat::R8].m_internalFmt = GL_LUMINANCE;
							s_textureFormat[TextureFormat::R8].m_fmt         = GL_LUMINANCE;
						}
					}
				}

				for (uint32_t ii = 0; ii < TextureFormat::Count; ++ii)
				{
					if (TextureFormat::Unknown != ii
					&&  TextureFormat::UnknownDepth != ii)
					{
						s_textureFormat[ii].m_supported = isTextureFormatValid(TextureFormat::Enum(ii) );
					}
				}

				if (BX_ENABLED(0) )
				{
					// Disable all compressed texture formats. For testing only.
					for (uint32_t ii = 0; ii < TextureFormat::Unknown; ++ii)
					{
						s_textureFormat[ii].m_supported = false;
					}
				}

				const bool computeSupport = false
					|| !!(BGFX_CONFIG_RENDERER_OPENGLES >= 31)
					|| s_extension[Extension::ARB_compute_shader].m_supported
					;

				for (uint32_t ii = 0; ii < TextureFormat::Count; ++ii)
				{
					const TextureFormat::Enum fmt = TextureFormat::Enum(ii);

					uint32_t supported = BGFX_CAPS_FORMAT_TEXTURE_NONE;

					const bool volume = true
						&& !bimg::isDepth(bimg::TextureFormat::Enum(fmt) )
						&& !bimg::isCompressed(bimg::TextureFormat::Enum(fmt) )
						;

					supported |= s_textureFormat[ii].m_supported
						? BGFX_CAPS_FORMAT_TEXTURE_2D
						| BGFX_CAPS_FORMAT_TEXTURE_CUBE
						| (volume ? BGFX_CAPS_FORMAT_TEXTURE_3D : BGFX_CAPS_FORMAT_TEXTURE_NONE)
						: BGFX_CAPS_FORMAT_TEXTURE_NONE
						;

					supported |= isTextureFormatValid(fmt, true)
						? BGFX_CAPS_FORMAT_TEXTURE_2D_SRGB
						| BGFX_CAPS_FORMAT_TEXTURE_CUBE_SRGB
						| (volume ? BGFX_CAPS_FORMAT_TEXTURE_3D_SRGB : BGFX_CAPS_FORMAT_TEXTURE_NONE)
						: BGFX_CAPS_FORMAT_TEXTURE_NONE
						;

					if (!bimg::isCompressed(bimg::TextureFormat::Enum(fmt) ) )
					{
						supported |= isTextureFormatValid(fmt, false, true)
							? BGFX_CAPS_FORMAT_TEXTURE_MIP_AUTOGEN
							: BGFX_CAPS_FORMAT_TEXTURE_NONE
							;
					}

					supported |= computeSupport
						&& isImageFormatValid(fmt)
						? (BGFX_CAPS_FORMAT_TEXTURE_IMAGE_READ | BGFX_CAPS_FORMAT_TEXTURE_IMAGE_WRITE)
						: BGFX_CAPS_FORMAT_TEXTURE_NONE
						;

					supported |= isFramebufferFormatValid(fmt)
						? BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER
						: BGFX_CAPS_FORMAT_TEXTURE_NONE
						;

					supported |= isFramebufferFormatValid(fmt, false, true)
						? BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER
						: BGFX_CAPS_FORMAT_TEXTURE_NONE
						;

					if (NULL != glGetInternalformativ)
					{
						GLint maxSamples = 0;
						glGetInternalformativ(GL_RENDERBUFFER
							, s_textureFormat[ii].m_internalFmt
							, GL_SAMPLES
							, 1
							, &maxSamples
							);
						GLenum err = getGlError();
						supported |= 0 == err && maxSamples > 0
							? BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER_MSAA
							: BGFX_CAPS_FORMAT_TEXTURE_NONE
							;

						maxSamples = 0;
						glGetInternalformativ(GL_TEXTURE_2D_MULTISAMPLE
							, s_textureFormat[ii].m_internalFmt
							, GL_SAMPLES
							, 1
							, &maxSamples
							);
						err = getGlError();
						supported |= 0 == err && maxSamples > 0
							? BGFX_CAPS_FORMAT_TEXTURE_MSAA
							: BGFX_CAPS_FORMAT_TEXTURE_NONE
							;
					}

					g_caps.formats[ii] = supported;
				}

				g_caps.formats[TextureFormat::BGRA8] |= BGFX_CAPS_FORMAT_TEXTURE_BACKBUFFER;

				g_caps.supported |= !!(BGFX_CONFIG_RENDERER_OPENGL || m_gles3)
					|| s_extension[Extension::OES_texture_3D].m_supported
					? BGFX_CAPS_TEXTURE_3D
					: 0
					;
				g_caps.supported |= !!(BGFX_CONFIG_RENDERER_OPENGL || m_gles3)
					|| s_extension[Extension::EXT_shadow_samplers].m_supported
					? BGFX_CAPS_TEXTURE_COMPARE_ALL
					: 0
					;
				g_caps.supported |= !!(BGFX_CONFIG_RENDERER_OPENGL || m_gles3)
					|| s_extension[Extension::OES_vertex_half_float].m_supported
					? BGFX_CAPS_VERTEX_ATTRIB_HALF
					: 0
					;
				g_caps.supported |= false
					|| s_extension[Extension::ARB_vertex_type_2_10_10_10_rev].m_supported
					|| s_extension[Extension::OES_vertex_type_10_10_10_2].m_supported
					? BGFX_CAPS_VERTEX_ATTRIB_UINT10
					: 0
					;
				g_caps.supported |= !!(BGFX_CONFIG_RENDERER_OPENGL || m_gles3)
					|| s_extension[Extension::EXT_frag_depth].m_supported
					? BGFX_CAPS_FRAGMENT_DEPTH
					: 0
					;
				g_caps.supported |= s_extension[Extension::ARB_draw_buffers_blend].m_supported
					? BGFX_CAPS_BLEND_INDEPENDENT
					: 0
					;
				g_caps.supported |= s_extension[Extension::INTEL_fragment_shader_ordering].m_supported
					? BGFX_CAPS_FRAGMENT_ORDERING
					: 0
					;
				g_caps.supported |= !!(BGFX_CONFIG_RENDERER_OPENGL || m_gles3)
					|| s_extension[Extension::OES_element_index_uint].m_supported
					? BGFX_CAPS_INDEX32
					: 0
					;

				const bool drawIndirectSupported = false
					|| s_extension[Extension::AMD_multi_draw_indirect].m_supported
					|| s_extension[Extension::ARB_draw_indirect      ].m_supported
					|| s_extension[Extension::ARB_multi_draw_indirect].m_supported
					|| s_extension[Extension::EXT_multi_draw_indirect].m_supported
					;

				if (drawIndirectSupported)
				{
					if (NULL == glMultiDrawArraysIndirect
					||  NULL == glMultiDrawElementsIndirect)
					{
						glMultiDrawArraysIndirect   = stubMultiDrawArraysIndirect;
						glMultiDrawElementsIndirect = stubMultiDrawElementsIndirect;
					}
				}

				g_caps.supported |= drawIndirectSupported
					? BGFX_CAPS_DRAW_INDIRECT
					: 0
					;

				g_caps.supported |= s_extension[Extension::ARB_indirect_parameters].m_supported
					? BGFX_CAPS_DRAW_INDIRECT_COUNT
					: 0
					;

				if (BX_ENABLED(BX_PLATFORM_EMSCRIPTEN)
				||  NULL == glPolygonMode)
				{
					glPolygonMode = stubPolygonMode;
				}

				if (s_extension[Extension::ARB_copy_image].m_supported
				||  s_extension[Extension::EXT_copy_image].m_supported
				||  s_extension[Extension:: NV_copy_image].m_supported
				||  s_extension[Extension::OES_copy_image].m_supported)
				{
					m_blitSupported = NULL != glCopyImageSubData;
				}

				if (s_extension[Extension::ARB_texture_view].m_supported
				||  s_extension[Extension::EXT_texture_view].m_supported
				||  s_extension[Extension::OES_texture_view].m_supported)
				{
					m_textureViewSupported = NULL != glTextureView;
				}

				m_depthStencilTexturingSupported = false
					|| s_extension[Extension::ARB_stencil_texturing].m_supported
					|| BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL   >= 43)
					|| BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGLES >= 31)
					;

				m_blitFboSupported     = !m_blitSupported && BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGLES);
				m_readBackFboSupported = !m_readBackSupported;

				g_caps.supported |= m_blitSupported || m_blitFboSupported
					? BGFX_CAPS_TEXTURE_BLIT
					: 0
					;

				g_caps.supported |= m_readBackSupported || m_readBackFboSupported
					? BGFX_CAPS_TEXTURE_READ_BACK
					: 0
					;

				g_caps.supported |= BGFX_CAPS_TEXTURE_EXTERNAL;

				g_caps.supported |= false
					|| s_extension[Extension::EXT_texture_array].m_supported
					|| s_extension[Extension::EXT_gpu_shader4].m_supported
					|| (m_gles3 && !BX_ENABLED(BX_PLATFORM_EMSCRIPTEN) )
					? BGFX_CAPS_TEXTURE_2D_ARRAY
					: 0
					;

				g_caps.supported |= false
					|| s_extension[Extension::EXT_gpu_shader4].m_supported
					|| (m_gles3 && !BX_ENABLED(BX_PLATFORM_EMSCRIPTEN) )
					? BGFX_CAPS_VERTEX_ID
					: 0
					;

				g_caps.supported |= false
					|| BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL >= 32)
					|| (m_gles3 && !BX_ENABLED(BX_PLATFORM_EMSCRIPTEN) && BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGLES >= 32) )
					? BGFX_CAPS_PRIMITIVE_ID
					: 0
					;

				g_caps.supported |= false
					|| s_extension[Extension::ARB_texture_cube_map_array].m_supported
					|| s_extension[Extension::EXT_texture_cube_map_array].m_supported
					? BGFX_CAPS_TEXTURE_CUBE_ARRAY
					: 0
					;

				g_caps.limits.maxTextureSize     = uint32_t(glGet(GL_MAX_TEXTURE_SIZE) );
				g_caps.limits.maxTextureLayers   = BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL >= 30) || BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGLES >= 30) || s_extension[Extension::EXT_texture_array].m_supported ? uint16_t(bx::max(glGet(GL_MAX_ARRAY_TEXTURE_LAYERS), 1) ) : 1;
				g_caps.limits.maxComputeBindings = computeSupport ? BGFX_MAX_COMPUTE_BINDINGS : 0;
				g_caps.limits.maxVertexStreams   = BGFX_CONFIG_MAX_VERTEX_STREAMS;
				g_caps.limits.maxVertexAttributes = uint32_t(glGet(GL_MAX_VERTEX_ATTRIBS) );
				g_caps.limits.maxInstanceData    = bx::min<uint32_t>(g_caps.limits.maxInstanceData, g_caps.limits.maxVertexAttributes);

				if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL)
				||  m_gles3
				||  s_extension[Extension::EXT_draw_buffers  ].m_supported
				||  s_extension[Extension::WEBGL_draw_buffers].m_supported)
				{
					g_caps.limits.maxFBAttachments = uint8_t(bx::clamp(
						  glGet(GL_MAX_DRAW_BUFFERS)
						, 1
						, BGFX_CONFIG_MAX_FRAME_BUFFER_ATTACHMENTS)
						);
				}

				if (!BX_ENABLED(BGFX_CONFIG_GL_NORMALIZE_NDC_CONVENTIONS) )
				{
					g_caps.homogeneousDepth = true;
					g_caps.originBottomLeft = true;
				}

				m_vaoSupport = !BX_ENABLED(BX_PLATFORM_EMSCRIPTEN)
					&& (m_gles3
						|| s_extension[Extension::ARB_vertex_array_object].m_supported
						|| s_extension[Extension::OES_vertex_array_object].m_supported
						);

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				EglGlFaultScope fault;
				fault.begin(m_glctx, "initialization", 0, UINT16_MAX, UINT16_MAX, NULL, 0, 0);
#endif
				createVertexArray(false);
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				if (const uint32_t id = fault.finish(); 0 != id)
				{
					bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=reject-initialization\n", id);
					destroyVertexArray();
					m_glctx.destroy();
					unloadRenderDoc(m_renderdocdll);
					return false;
				}
#endif

				m_samplerObjectSupport = false
					|| m_gles3
					|| s_extension[Extension::ARB_sampler_objects].m_supported
					;

				m_shadowSamplersSupport = !!(BGFX_CONFIG_RENDERER_OPENGL || m_gles3)
					|| s_extension[Extension::EXT_shadow_samplers].m_supported
					;

				GLint numFormats = 0;
				GL_CHECK(glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &numFormats) );
				m_programBinarySupport = !BX_ENABLED(BX_PLATFORM_EMSCRIPTEN)
					&& (m_gles3
						|| s_extension[Extension::ARB_get_program_binary].m_supported
						|| s_extension[Extension::OES_get_program_binary].m_supported
						|| s_extension[Extension::IMG_shader_binary     ].m_supported
						) && numFormats > 0;

				m_textureSwizzleSupport = false
					|| s_extension[Extension::ARB_texture_swizzle].m_supported
					|| s_extension[Extension::EXT_texture_swizzle].m_supported
					;

				m_depthTextureSupport = !!(BGFX_CONFIG_RENDERER_OPENGL || m_gles3)
					|| s_extension[Extension::ANGLE_depth_texture       ].m_supported
					|| s_extension[Extension::CHROMIUM_depth_texture    ].m_supported
					|| s_extension[Extension::GOOGLE_depth_texture      ].m_supported
					|| s_extension[Extension::OES_depth_texture         ].m_supported
					|| s_extension[Extension::MOZ_WEBGL_depth_texture   ].m_supported
					|| s_extension[Extension::WEBGL_depth_texture       ].m_supported
					|| s_extension[Extension::WEBKIT_WEBGL_depth_texture].m_supported
					;

				m_timerQuerySupport = false
					|| s_extension[Extension::ANGLE_timer_query       ].m_supported
					|| s_extension[Extension::ARB_timer_query         ].m_supported
					|| s_extension[Extension::EXT_disjoint_timer_query].m_supported
					|| s_extension[Extension::EXT_timer_query         ].m_supported
					;

				m_timerQuerySupport &= true
					&& NULL != glGenQueries
					&& NULL != glDeleteQueries
					&& NULL != glQueryCounter
					&& NULL != glGetQueryObjectiv
					&& NULL != glGetQueryObjectui64v
					;

				m_occlusionQuerySupport = false
					|| s_extension[Extension::ARB_occlusion_query        ].m_supported
					|| s_extension[Extension::ARB_occlusion_query2       ].m_supported
					|| s_extension[Extension::EXT_occlusion_query_boolean].m_supported
					|| s_extension[Extension::NV_occlusion_query         ].m_supported
					;

				m_occlusionQuerySupport &= true
					&& NULL != glGenQueries
					&& NULL != glDeleteQueries
					&& NULL != glBeginQuery
					&& NULL != glEndQuery
					&& NULL != glGetQueryObjectiv
					;

				m_atocSupport = s_extension[Extension::ARB_multisample].m_supported;
				m_conservativeRasterSupport = s_extension[Extension::NV_conservative_raster].m_supported;

				m_imageLoadStoreSupport = false
					|| s_extension[Extension::ARB_shader_image_load_store].m_supported
					|| s_extension[Extension::EXT_shader_image_load_store].m_supported
					;

				g_caps.supported |= 0
					| (m_atocSupport               ? BGFX_CAPS_ALPHA_TO_COVERAGE      : 0)
					| (m_conservativeRasterSupport ? BGFX_CAPS_CONSERVATIVE_RASTER    : 0)
					| (m_occlusionQuerySupport     ? BGFX_CAPS_OCCLUSION_QUERY        : 0)
					| (m_depthTextureSupport       ? BGFX_CAPS_TEXTURE_COMPARE_LEQUAL : 0)
					| (computeSupport              ? BGFX_CAPS_COMPUTE                : 0)
					| (m_imageLoadStoreSupport     ? BGFX_CAPS_IMAGE_RW               : 0)
					;

				g_caps.supported |= m_glctx.getCaps();

				if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGLES) )
				{
					m_srgbWriteControlSupport = s_extension[Extension::EXT_sRGB_write_control].m_supported;

					m_borderColorSupport = s_extension[Extension::NV_texture_border_clamp].m_supported;
					s_textureAddress[BGFX_SAMPLER_U_BORDER>>BGFX_SAMPLER_U_SHIFT] = s_extension[Extension::NV_texture_border_clamp].m_supported
						? GL_CLAMP_TO_BORDER
						: GL_CLAMP_TO_EDGE
						;
				}

				if (s_extension[Extension::EXT_texture_filter_anisotropic].m_supported)
				{
					GL_CHECK(glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &m_maxAnisotropyDefault) );
				}

				if (m_gles3
				||  s_extension[Extension::ARB_texture_multisample].m_supported
				||  s_extension[Extension::ANGLE_framebuffer_multisample].m_supported
				||  s_extension[Extension::EXT_multisampled_render_to_texture].m_supported)
				{
					GL_CHECK(glGetIntegerv(GL_MAX_SAMPLES, &m_maxMsaa) );
				}

#if BGFX_CONFIG_RENDERER_OPENGLES && (BGFX_CONFIG_RENDERER_OPENGLES < 30)
				if (!m_maxMsaa  && s_extension[Extension::IMG_multisampled_render_to_texture].m_supported)
				{
					GL_CHECK(glGetIntegerv(GL_MAX_SAMPLES_IMG, &m_maxMsaa) );
				}
#endif // BGFX_CONFIG_RENDERER_OPENGLES < 30

				if (s_extension[Extension::OES_read_format].m_supported
				&& (s_extension[Extension::IMG_read_format].m_supported	|| s_extension[Extension::EXT_read_format_bgra].m_supported) )
				{
					m_readPixelsFmt = GL_BGRA;
				}
				else
				{
					m_readPixelsFmt = GL_RGBA;
				}

				if (m_gles3)
				{
					g_caps.supported |= BGFX_CAPS_INSTANCING;
				}
				else
				{
					if (s_extension[Extension::ANGLE_instanced_arrays].m_supported
					||  s_extension[Extension::  ARB_instanced_arrays].m_supported
					||  s_extension[Extension::  EXT_instanced_arrays].m_supported
					|| (s_extension[Extension::   NV_instanced_arrays].m_supported && s_extension[Extension::NV_draw_instanced].m_supported)
					   )
					{
						if (NULL != glVertexAttribDivisor
						&&  NULL != glDrawArraysInstanced
						&&  NULL != glDrawElementsInstanced)
						{
							g_caps.supported |= BGFX_CAPS_INSTANCING;
						}
						else if (NULL != glVertexAttribDivisorNV
							 &&  NULL != glDrawArraysInstancedNV
							 &&  NULL != glDrawElementsInstancedNV)
						{
							glVertexAttribDivisor   = glVertexAttribDivisorNV;
							glDrawArraysInstanced   = glDrawArraysInstancedNV;
							glDrawElementsInstanced = glDrawElementsInstancedNV;

							g_caps.supported |= BGFX_CAPS_INSTANCING;
						}
					}

					if (0 == (g_caps.supported & BGFX_CAPS_INSTANCING) )
					{
						glVertexAttribDivisor   = stubVertexAttribDivisor;
						glDrawArraysInstanced   = stubDrawArraysInstanced;
						glDrawElementsInstanced = stubDrawElementsInstanced;
					}
				}

				g_caps.supported |= s_extension[Extension::ARB_shader_viewport_layer_array].m_supported
					? BGFX_CAPS_VIEWPORT_LAYER_ARRAY
					: 0
					;

				g_caps.supported |= BX_ENABLED(BX_PLATFORM_WINRT) ? BGFX_CAPS_TRANSPARENT_BACKBUFFER : 0;

				if (s_extension[Extension::ARB_debug_output].m_supported
				||  s_extension[Extension::KHR_debug].m_supported)
				{
					if (NULL != glDebugMessageControl
					&&  NULL != glDebugMessageInsert
					&&  NULL != glDebugMessageCallback
					&&  NULL != glGetDebugMessageLog)
					{
						GL_CHECK(glDebugMessageCallback(debugProcCb, NULL) );
						GL_CHECK(glDebugMessageControl(GL_DONT_CARE
							, GL_DONT_CARE
							, GL_DEBUG_SEVERITY_MEDIUM
							, 0
							, NULL
							, GL_TRUE
							) );
					}
				}
				else
				{
					glPushDebugGroup = stubPushDebugGroup;
					glPopDebugGroup  = stubPopDebugGroup;
					glObjectLabel    = stubObjectLabel;
				}

				if (NULL == glPushDebugGroup
				||  NULL == glPopDebugGroup)
				{
					glPushDebugGroup = stubPushDebugGroup;
					glPopDebugGroup  = stubPopDebugGroup;
				}

				if (NULL == glObjectLabel)
				{
					glObjectLabel = stubObjectLabel;
				}

				if (s_extension[Extension::ARB_seamless_cube_map].m_supported)
				{
					GL_CHECK(glEnable(GL_TEXTURE_CUBE_MAP_SEAMLESS) );
				}

				if (NULL != glProvokingVertex
				&&  s_extension[Extension::ARB_provoking_vertex].m_supported)
				{
					GL_CHECK(glProvokingVertex(GL_FIRST_VERTEX_CONVENTION) );
				}

				if (NULL == glInsertEventMarker
				||  !s_extension[Extension::EXT_debug_marker].m_supported)
				{
					glInsertEventMarker = stubInsertEventMarker;
				}

				m_maxLabelLen = BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGLES >= 32) || BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL >= 43) || s_extension[Extension::KHR_debug].m_supported ? uint16_t(glGet(GL_MAX_LABEL_LENGTH) ) : 0;

				setGraphicsDebuggerPresent(false
					|| s_extension[Extension::EXT_debug_tool].m_supported
					|| NULL != findModule("Nvda.Graphics.Interception.dll")
					);

				if (NULL == glInvalidateFramebuffer)
				{
					glInvalidateFramebuffer = stubInvalidateFramebuffer;
				}

				if (NULL == glFramebufferTexture)
				{
					glFramebufferTexture = stubFramebufferTexture;
				}

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				s_eglQueryContext = &m_glctx;
				s_eglQueryFrame = 0;
#endif
				if (m_timerQuerySupport)
				{
					m_timerQuerySupport = m_gpuTimer.create();
				}

				if (m_occlusionQuerySupport)
				{
					m_occlusionQuerySupport = m_occlusionQuery.create();
					if (!m_occlusionQuerySupport)
					{
						g_caps.supported &= ~BGFX_CAPS_OCCLUSION_QUERY;
					}
				}

				// Init reserved part of view name.
				for (uint32_t ii = 0; ii < BGFX_CONFIG_MAX_VIEWS; ++ii)
				{
					bx::snprintf(s_viewName[ii], BGFX_CONFIG_MAX_VIEW_NAME_RESERVED+1, "%3d   ", ii);
				}

				m_needPresent = false;
			}

			if (BGFX_OPENGL_STARTUP_API_UNKNOWN != startup.api)
			{
				startup.state = BGFX_OPENGL_STARTUP_READY;
			}
			return true;

		error:
			switch (errorState)
			{
			case ErrorState::Default:
				break;
			}

			m_glctx.destroy();

			unloadRenderDoc(m_renderdocdll);
			return false;
		}

		void shutdown()
		{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (m_glctx.m_contextLost)
			{
				s_eglQueryContext = NULL;
				for (ProgramGL& program : m_program)
				{
					program.destroy(false);
				}
				for (void* uniform : m_uniforms)
				{
					bx::free(g_allocator, uniform);
				}
				for (uint32_t ii = 1; ii < m_numWindows; ++ii)
				{
					m_glctx.destroySwapChain(m_frameBuffers[m_windows[ii].idx].m_swapChain);
				}
				captureFinish();
				m_glctx.destroy();
				unloadRenderDoc(m_renderdocdll);
				return;
			}
#endif
			if (m_vaoSupport)
			{
				GL_CHECK(glBindVertexArray(0) );
				destroyVertexArray();
			}

			captureFinish();

			invalidateCache();

			if (m_timerQuerySupport)
			{
				m_gpuTimer.destroy();
			}

			if (m_occlusionQuerySupport)
			{
				m_occlusionQuery.destroy();
			}
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			s_eglQueryContext = NULL;
#endif

			destroyMsaaFbo();
			m_glctx.destroy();

			m_flip = false;

			unloadRenderDoc(m_renderdocdll);
		}

		RendererType::Enum getRendererType() const override
		{
			if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) )
			{
				return RendererType::OpenGL;
			}

			return RendererType::OpenGLES;
		}

		const char* getRendererName() const override
		{
			return BGFX_RENDERER_OPENGL_NAME;
		}

		bool isDeviceRemoved() override
		{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			return m_glctx.m_contextLost;
#else
			return false;
#endif
		}

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		uint32_t retireEglContext(int32_t _error, FrameBufferHandle _handle, const char* _phase)
		{
			if (EGL_CONTEXT_LOST != _error)
			{
				return 0;
			}
			if (m_glctx.m_contextLost && 0 != m_glctx.m_contextLossFault)
			{
				return m_eglMainBindFault = m_glctx.m_contextLossFault;
			}

			BGFX_FATAL(!isEglGlStrict(), Fatal::DebugCheck, "EGL context failure: 0x%x", _error);
			const uint32_t fault = 0 != m_eglMainBindFault ? m_eglMainBindFault : ++s_eglFaultSerial;
			m_eglMainBindFault = fault;
			bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u phase=%s action=retire-device error=0x%x window=%u frame=%u actualContext=%p expectedContext=%p\n"
				, fault, _phase, _error, _handle.idx, m_eglFrameNum, m_glctx.currentContext(), m_glctx.contextFor(NULL)
				);
			notifyEglFault(OpenGLFaultAction::RetireDevice, fault, _handle);
			m_glctx.abandon(fault);
			return fault;
		}

		void deferMainEglContext(int32_t _error, const char* _phase, uint32_t _fault = 0)
		{
			const bool newBindingFailure = 0 == m_eglMainBindFault;
			if (newBindingFailure)
			{
				if (0 == _fault)
				{
					_fault = eglPendingResourceFault();
				}
				m_eglMainBindFault = 0 != _fault ? _fault : ++s_eglFaultSerial;
			}
			if (EGL_CONTEXT_LOST == _error)
			{
				retireEglContext(_error, BGFX_INVALID_HANDLE, _phase);
			}
			else
			{
				BGFX_FATAL(!isEglGlStrict(), Fatal::DebugCheck, "EGL main eglMakeCurrent failed: 0x%x", _error);
				if (newBindingFailure || m_eglMainBindLoggedError != _error
				|| m_eglFrameNum - m_eglMainBindLoggedFrame >= 120)
				{
					m_eglMainBindLoggedError = _error;
					m_eglMainBindLoggedFrame = m_eglFrameNum;
					bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u phase=%s operation=eglMakeCurrent error=0x%x action=defer-main-bind frame=%u actualContext=%p expectedContext=%p\n"
						, m_eglMainBindFault, _phase, _error, m_eglFrameNum, m_glctx.currentContext(), m_glctx.contextFor(NULL));
				}
			}
			m_eglMainBindFailedFrame = m_eglFrameNum;
			suppressEglFrameOutput(m_eglMainBindFault);
		}

		bool bindMainEglContext(const char* _phase)
		{
			if (0 != m_eglMainBindFault && m_eglMainBindFailedFrame == m_eglFrameNum)
			{
				return false;
			}
			int32_t result = m_glctx.makeCurrentStatus(NULL);
			if (EGL_SUCCESS != result && EGL_CONTEXT_LOST != result)
			{
				const int32_t originalError = result;
				result = m_glctx.makeCurrentStatus(NULL);
				if (EGL_SUCCESS == result)
				{
					uint32_t fault = 0 != m_eglMainBindFault ? m_eglMainBindFault : eglPendingResourceFault();
					if (0 == fault)
					{
						fault = ++s_eglFaultSerial;
					}
					bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u phase=%s operation=eglMakeCurrent error=0x%x action=retry-main-bind frame=%u actualContext=%p expectedContext=%p\n"
						, fault, _phase, originalError, m_eglFrameNum, m_glctx.currentContext(), m_glctx.contextFor(NULL));
					bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=retry-main-bind-succeeded frame=%u\n", fault, m_eglFrameNum);
				}
			}
			if (EGL_SUCCESS != result)
			{
				deferMainEglContext(result, _phase);
				return false;
			}
			if (0 != m_eglMainBindFault)
			{
				const uint32_t id = m_eglMainBindFault;
				m_eglMainBindFault = 0;
				m_fbh = BGFX_INVALID_HANDLE;
				m_fbDiscard = BGFX_CLEAR_NONE;
				m_rtMsaa = false;
				m_currentFbo = m_backBufferFbo;
				EglGlFaultScope scope;
				scope.begin(m_glctx, "resume-main-bind", m_eglFrameNum, UINT16_MAX, kInvalidHandle, NULL, m_currentFbo, m_vao);
				GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_currentFbo) );
				if (0 == m_vao)
				{
					createVertexArray(false);
				}
				m_eglPendingAnnotationFault = scope.finish();
				m_eglFrameResourceFault = m_eglPendingAnnotationFault;
				bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=resume-main-bind frame=%u actualContext=%p expectedContext=%p\n"
					, id, m_eglFrameNum, m_glctx.currentContext(), m_glctx.contextFor(NULL));
			}
			return true;
		}

		uint32_t prepareResourceCommands(uint32_t _frame, const char* _phase)
		{
			m_eglFrameNum = _frame;
			if (m_vaoOnSwapChain && 0 != m_eglMainBindFault)
			{
				destroyVertexArray();
			}
			bindMainEglContext(_phase);
			return m_eglMainBindFault;
		}

		uint32_t resourceContextFault() const
		{
			return m_glctx.m_contextLost ? m_glctx.m_contextLossFault : m_eglMainBindFault;
		}

		void abandonResourceContext()
		{
			m_glctx.abandon(m_eglMainBindFault);
		}

		void flipEglWindow(FrameBufferHandle _handle, FrameBufferGL& _fb)
		{
			const char* operation;
			const int32_t error = m_glctx.swapStatus(_fb.m_swapChain, &operation);
			if (EGL_SUCCESS != error)
			{
				BGFX_FATAL(!isEglGlStrict(), Fatal::DebugCheck, "%s failed: 0x%x", operation, error);
				if (retireEglContext(error, _handle, "present") )
				{
					return;
				}
				if (0 == _fb.m_eglLastPresentFault)
				{
					_fb.m_eglLastPresentFault = ++s_eglFaultSerial;
					bgfx::trace(__FILE__, uint16_t(__LINE__)
						, "EGL GL fault #%u phase=present operation=%s error=0x%x action=skip-present window=%u frame=%u actualContext=%p expectedContext=%p window_generation=%u\n"
						, _fb.m_eglLastPresentFault, operation, error
						, _handle.idx, m_eglFrameNum, m_glctx.currentContext(), m_glctx.contextFor(_fb.m_swapChain), _fb.m_eglWindowGeneration
						);
				}
				notifyEglFault(OpenGLFaultAction::DropWindow, _fb.m_eglLastPresentFault, _handle);
			}
			else if (0 != _fb.m_eglLastPresentFault)
			{
				bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=resume-present window=%u frame=%u window_generation=%u\n"
					, _fb.m_eglLastPresentFault, _handle.idx, m_eglFrameNum, _fb.m_eglWindowGeneration);
				notifyEglFault(OpenGLFaultAction::ResumeWindow, _fb.m_eglLastPresentFault, _handle);
				_fb.m_eglLastPresentFault = 0;
			}
		}
#endif

		void flip() override
		{
			if (m_flip)
			{
				for (uint32_t ii = 1, num = m_numWindows; ii < num; ++ii)
				{
					FrameBufferGL& frameBuffer = m_frameBuffers[m_windows[ii].idx];
					if (frameBuffer.m_needPresent)
					{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
						flipEglWindow(m_windows[ii], frameBuffer);
						if (m_glctx.m_contextLost)
						{
							return;
						}
#elif BGFX_USE_WGL
						m_glctx.swap(frameBuffer.m_swapChain
							, frameBuffer.m_wglTracksClientExtent ? frameBuffer.m_width : 0
							, frameBuffer.m_height
							);
#else
						m_glctx.swap(frameBuffer.m_swapChain);
#endif
						frameBuffer.m_needPresent = false;
					}
				}

				// The window swaps can leave a secondary context current.
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				if (!bindMainEglContext("present-restore-main") )
				{
					return;
				}
#elif BGFX_USE_WGL
				if (!bindMainWglContext() )
				{
					return;
				}
#elif BGFX_USE_EGL
				m_glctx.makeCurrent(NULL);
#endif
				if (m_needPresent
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				&& 0 == m_eglMainOutputFault
#endif
				)
				{
					m_needPresent = false;
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
					EglGlFaultScope binding;
					binding.begin(m_glctx, "present-main", m_eglFrameNum, UINT16_MAX, UINT16_MAX, NULL, m_backBufferFbo, m_vao);
#endif
					GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_backBufferFbo) );
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
					if (const uint32_t id = binding.finish(); 0 != id)
					{
						bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=skip-main-present frame=%u\n", id, m_eglFrameNum);
						return;
					}
					const int32_t error = m_glctx.swapStatus();
					if (EGL_SUCCESS != error)
					{
						BGFX_FATAL(!isEglGlStrict(), Fatal::DebugCheck, "eglSwapBuffers failed: 0x%x", error);
						if (!retireEglContext(error, BGFX_INVALID_HANDLE, "present") )
						{
							const uint32_t id = ++s_eglFaultSerial;
							bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u phase=present action=skip-main-present error=0x%x frame=%u\n"
								, id, error, m_eglFrameNum);
						}
					}
#else
					m_glctx.swap();
#endif
				}
			}
		}

		template <typename Buffer, typename... Args>
		void createBuffer(Buffer& _buffer, uint16_t _handle, Args... _args)
		{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			EglGlFaultScope scope;
			scope.begin(m_glctx, "resource-create-buffer", m_eglFrameNum, UINT16_MAX, UINT16_MAX, NULL, m_currentFbo, m_vao);
			Buffer buffer{};
			buffer.create(_args...);
			if (0 != scope.m_fault && !m_glctx.m_contextLost)
			{
				releaseEglFailedSetupObject("glDeleteBuffers", glDeleteBuffers, buffer.m_id);
			}
			if (const uint32_t fault = scope.finish(); 0 != fault)
			{
				setEglContentFault(_buffer.m_replayWriteFault, fault, m_eglInvalidBufferCount);
				bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=discard-incomplete-buffer handle=%u object=%u frame=%u\n"
					, fault, _handle, buffer.m_id, m_eglFrameNum);
				return;
			}
			_buffer = buffer;
#else
			BX_UNUSED(_handle);
			_buffer.create(_args...);
#endif
		}

		void createIndexBuffer(IndexBufferHandle _handle, const Memory* _mem, uint16_t _flags) override
		{
			createBuffer(m_indexBuffers[_handle.idx], _handle.idx, _mem->size, _mem->data, _flags);
		}

		void destroyIndexBuffer(IndexBufferHandle _handle) override
		{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			setEglContentFault(m_indexBuffers[_handle.idx].m_replayWriteFault, 0, m_eglInvalidBufferCount);
#endif
			m_indexBuffers[_handle.idx].destroy();
		}

		void createVertexLayout(VertexLayoutHandle _handle, const VertexLayout& _layout) override
		{
			VertexLayout& layout = m_vertexLayouts[_handle.idx];
			bx::memCopy(&layout, &_layout, sizeof(VertexLayout) );
			dump(layout);
		}

		void destroyVertexLayout(VertexLayoutHandle /*_handle*/) override
		{
		}

		void createVertexBuffer(VertexBufferHandle _handle, const Memory* _mem, VertexLayoutHandle _layoutHandle, uint16_t _flags) override
		{
			createBuffer(m_vertexBuffers[_handle.idx], _handle.idx, _mem->size, _mem->data, _layoutHandle, _flags);
		}

		void destroyVertexBuffer(VertexBufferHandle _handle) override
		{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			setEglContentFault(m_vertexBuffers[_handle.idx].m_replayWriteFault, 0, m_eglInvalidBufferCount);
#endif
			m_vertexBuffers[_handle.idx].destroy();
		}

		void createDynamicIndexBuffer(IndexBufferHandle _handle, uint32_t _size, uint16_t _flags) override
		{
			createBuffer(m_indexBuffers[_handle.idx], _handle.idx, _size, static_cast<void*>(NULL), _flags);
		}

		void updateDynamicIndexBuffer(IndexBufferHandle _handle, uint32_t _offset, uint32_t _size, const Memory* _mem) override
		{
			updateBuffer(m_indexBuffers[_handle.idx], _offset, bx::min(_size, _mem->size), _mem->data);
		}

		void destroyDynamicIndexBuffer(IndexBufferHandle _handle) override
		{
			destroyIndexBuffer(_handle);
		}

		void createDynamicVertexBuffer(VertexBufferHandle _handle, uint32_t _size, uint16_t _flags) override
		{
			VertexLayoutHandle layoutHandle = BGFX_INVALID_HANDLE;
			createBuffer(m_vertexBuffers[_handle.idx], _handle.idx, _size, static_cast<void*>(NULL), layoutHandle, _flags);
		}

		void updateDynamicVertexBuffer(VertexBufferHandle _handle, uint32_t _offset, uint32_t _size, const Memory* _mem) override
		{
			updateBuffer(m_vertexBuffers[_handle.idx], _offset, bx::min(_size, _mem->size), _mem->data);
		}

		void destroyDynamicVertexBuffer(VertexBufferHandle _handle) override
		{
			destroyVertexBuffer(_handle);
		}

		template <typename Buffer>
		void updateBuffer(Buffer& _buffer, uint32_t _offset, uint32_t _size, void* _data)
		{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (0 == _buffer.m_id)
			{
				return;
			}
			if (0 != _buffer.m_replayWriteFault && 0 == _offset && _buffer.m_size == _size)
			{
				EglGlFaultScope scope;
				scope.begin(m_glctx, "restore-buffer", m_eglFrameNum, UINT16_MAX, UINT16_MAX, NULL, m_currentFbo, m_vao);
				_buffer.update(_offset, _size, _data);
				if (0 == scope.finish())
				{
					setEglContentFault(_buffer.m_replayWriteFault, 0, m_eglInvalidBufferCount);
				}
				return;
			}
#endif
			_buffer.update(_offset, _size, _data);
		}

		void createShader(ShaderHandle _handle, const Memory* _mem) override
		{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			EglGlFaultScope scope;
			scope.begin(m_glctx, "resource-create-shader", m_eglFrameNum, UINT16_MAX, UINT16_MAX, NULL, m_currentFbo, m_vao);
			ShaderGL shader;
			if (allowEglGlCall())
			{
				shader.create(_mem);
			}
			if (0 != scope.m_fault)
			{
				discardEglShaderObject("glDeleteShader", glDeleteShader, shader.m_id);
				shader.m_id = 0;
			}
			shader.m_creationFault = scope.finish();
			m_shaders[_handle.idx] = shader;
#else
			m_shaders[_handle.idx].create(_mem);
#endif
		}

		void destroyShader(ShaderHandle _handle) override
		{
			m_shaders[_handle.idx].destroy();
		}

		void createProgram(ProgramHandle _handle, ShaderHandle _vsh, ShaderHandle _fsh) override
		{
			const ShaderGL& vsh = m_shaders[_vsh.idx];
			const ShaderGL* fsh = isValid(_fsh) ? &m_shaders[_fsh.idx] : NULL;
			const uint64_t cacheId = (uint64_t(vsh.m_hash)<<32) | (NULL != fsh ? fsh->m_hash : 0);
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			ProgramGL& target = m_program[_handle.idx];
			const uint32_t rejectedShader = 0 != vsh.m_creationFault
				? vsh.m_creationFault
				: NULL != fsh ? fsh->m_creationFault : 0;
			if (0 != rejectedShader)
			{
				setEglContentFault(target.m_creationFault, rejectedShader, m_eglUnavailablePrograms);
				return;
			}
			EglGlFaultScope scope;
			scope.begin(m_glctx, "resource-create-program", m_eglFrameNum, UINT16_MAX, UINT16_MAX, NULL, m_currentFbo, m_vao);
			ProgramGL program{};
			const bool cache = allowEglGlCall() && program.create(vsh, fsh, cacheId);
			if (0 != scope.m_fault)
			{
				discardEglShaderObject("glDeleteProgram", glDeleteProgram, program.m_id);
				program.destroy(false);
			}
			if (const uint32_t fault = scope.finish(); 0 != fault)
			{
				setEglContentFault(target.m_creationFault, fault, m_eglUnavailablePrograms);
				return;
			}
			target = program;
			if (cache && m_programBinarySupport)
			{
				scope.begin(m_glctx, "resource-cache-program", m_eglFrameNum, UINT16_MAX, UINT16_MAX, NULL, m_currentFbo, m_vao);
				programCache(program.m_id, cacheId);
				scope.finish();
			}
#else
			ProgramGL& program = m_program[_handle.idx];
			if (program.create(vsh, fsh, cacheId))
			{
				programCache(program.m_id, cacheId);
			}
#endif
		}

		void destroyProgram(ProgramHandle _handle) override
		{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			setEglContentFault(m_program[_handle.idx].m_creationFault, 0, m_eglUnavailablePrograms);
#endif
			m_program[_handle.idx].destroy();
		}

		void* createTexture(TextureHandle _handle, const Memory* _mem, uint64_t _flags, uint8_t _skip, uint64_t _external) override
		{
			TextureGL& target = m_textures[_handle.idx];
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			EglGlFaultScope scope;
			scope.begin(m_glctx, "resource-create-texture", m_eglFrameNum, UINT16_MAX, UINT16_MAX, NULL, m_currentFbo, m_vao);
			TextureGL texture;
			if (0 == scope.m_fault)
			{
				texture.create(_handle.idx, _mem, _flags, _skip, _external);
				if (0 == scope.m_fault && 0 == texture.m_id && 0 == texture.m_rbo)
				{
					scope.fail(__FILE__, uint16_t(__LINE__), "TextureGL::create", GL_NONE, "texture-state", true);
				}
			}
			if (0 != scope.m_fault && !m_glctx.m_contextLost)
			{
				if (0 == _external)
				{
					releaseEglFailedSetupObject("glDeleteTextures", glDeleteTextures, texture.m_id);
				}
				releaseEglFailedSetupObject("glDeleteRenderbuffers", glDeleteRenderbuffers, texture.m_rbo);
			}
			if (const uint32_t fault = scope.finish(); 0 != fault)
			{
				setEglTextureContentFault(target, fault);
				bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=discard-incomplete-texture texture=%u object=%u frame=%u\n"
					, fault, _handle.idx, texture.m_id, m_eglFrameNum);
				return NULL;
			}
			setEglTextureContentFault(target, 0);
			target = texture;
#else
			target.create(_handle.idx, _mem, _flags, _skip, _external);
#endif
			return NULL;
		}

		void updateTexture(TextureHandle _handle, uint8_t _side, uint8_t _mip, const Rect& _rect, uint16_t _z, uint16_t _depth, uint16_t _pitch, const Memory* _mem) override
		{
			TextureGL& texture = m_textures[_handle.idx];
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (0 == texture.m_id)
			{
				return;
			}
			EglGlFaultScope scope;
			scope.begin(m_glctx, "resource-update-texture", m_eglFrameNum, UINT16_MAX, UINT16_MAX, NULL, m_currentFbo, m_vao);
			if (0 == scope.m_fault)
			{
				texture.update(_side, _mip, _rect, _z, _depth, _pitch, _mem);
			}
			if (0 != scope.m_fault && !m_glctx.m_contextLost && NULL != scope.m_expected
			&&  scope.m_expected == m_glctx.currentContext()
			&&  (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) || s_extension[Extension::EXT_unpack_subimage].m_supported))
			{
				glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
				if (const GLenum error = glGetError(); GL_NO_ERROR != error)
				{
					scope.fail(__FILE__, uint16_t(__LINE__), "glPixelStorei(GL_UNPACK_ROW_LENGTH, 0)", error, "cleanup");
					m_eglPendingAnnotationFault = scope.m_fault;
				}
			}
			if (const uint32_t fault = scope.finish(); 0 != fault)
			{
				if (texture.m_eglContentFault != fault)
				{
					bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=discard-texture-update texture=%u mip=%u layer=%u frame=%u\n"
						, fault, _handle.idx, _mip, _z, m_eglFrameNum);
					setEglTextureContentFault(texture, fault);
				}
				return;
			}
			if (0 != texture.m_eglContentFault
			&& GL_TEXTURE_2D == texture.m_target && 1 == texture.m_numMips
			&& 0 == _mip && 0 == _z && 1 >= _depth && 0 == _rect.m_x && 0 == _rect.m_y
			&& _rect.m_width >= texture.m_width && _rect.m_height >= texture.m_height)
			{
				bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=resume-texture-update texture=%u frame=%u\n"
					, texture.m_eglContentFault, _handle.idx, m_eglFrameNum);
				setEglTextureContentFault(texture, 0);
			}
#else
			texture.update(_side, _mip, _rect, _z, _depth, _pitch, _mem);
#endif
		}

		void clearTexture(TextureHandle _handle, uint8_t _mip, uint8_t _numMips, uint16_t _layer, uint16_t _numLayers) override
		{
			m_textures[_handle.idx].clear(_mip, _numMips, _layer, _numLayers);
		}

		void readTexture(TextureHandle _handle, void* _data, uint16_t _layer, uint8_t _mip) override
		{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			const uint32_t invalidTexture = m_textures[_handle.idx].m_eglContentFault;
			if (0 != m_eglFrameResourceFault || 0 != invalidTexture)
			{
				failEglReadback(0 != invalidTexture ? invalidTexture : m_eglFrameResourceFault, _data);
				return;
			}

			EglGlFaultScope fault;
			fault.begin(m_glctx, "readback", m_eglFrameNum, UINT16_MAX, UINT16_MAX
				, NULL, m_currentFbo, m_vao);
#endif
			readTextureImpl(_handle, _data, _layer, _mip);
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (const uint32_t id = fault.finish(); 0 != id)
			{
				if (!m_glctx.m_contextLost && NULL != fault.m_expected
				&& fault.m_expected == m_glctx.currentContext() )
				{
					EglGlFaultScope restore;
					restore.begin(m_glctx, "readback-restore", m_eglFrameNum, UINT16_MAX,
						UINT16_MAX, NULL, m_backBufferFbo, m_vao);
					GL_CHECK(glBindTexture(m_textures[_handle.idx].m_target, 0) );
					GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_backBufferFbo) );
					if (const uint32_t restoreFault = restore.finish(); 0 != restoreFault)
					{
						suppressEglFrameOutput(restoreFault);
					}
					else
					{
						m_currentFbo = m_backBufferFbo;
					}
				}
				failEglReadback(id, _data);
			}
#endif
		}

		void readTextureImpl(TextureHandle _handle, void* _data, uint16_t _layer, uint8_t _mip)
		{
			if (m_readBackSupported)
			{
				const TextureGL& texture = m_textures[_handle.idx];
				const bool compressed    = bimg::isCompressed(bimg::TextureFormat::Enum(texture.m_textureFormat) );

				if (texture.m_numLayers > 1
				&&  NULL != glGetTextureSubImage)
				{
					const uint32_t mipWidth  = bx::max<uint32_t>(1, texture.m_width  >> _mip);
					const uint32_t mipHeight = bx::max<uint32_t>(1, texture.m_height >> _mip);

					bimg::TextureInfo ti;
					bimg::imageGetSize(
						  &ti
						, uint16_t(mipWidth)
						, uint16_t(mipHeight)
						, 1
						, false
						, false
						, 1
						, bimg::TextureFormat::Enum(texture.m_textureFormat)
						);

					if (compressed)
					{
						GL_CHECK(glGetCompressedTextureSubImage(texture.m_id
							, _mip
							, 0
							, 0
							, _layer
							, mipWidth
							, mipHeight
							, 1
							, ti.storageSize
							, _data
							) );
					}
					else
					{
						GL_CHECK(glGetTextureSubImage(texture.m_id
							, _mip
							, 0
							, 0
							, _layer
							, mipWidth
							, mipHeight
							, 1
							, texture.m_fmt
							, texture.m_type
							, ti.storageSize
							, _data
							) );
					}
				}
				else
				{
					GL_CHECK(glBindTexture(texture.m_target, texture.m_id) );

					if (compressed)
					{
						GL_CHECK(glGetCompressedTexImage(texture.m_target
							, _mip
							, _data
							) );
					}
					else
					{
						GL_CHECK(glGetTexImage(texture.m_target
							, _mip
							, texture.m_fmt
							, texture.m_type
							, _data
							) );
					}

					GL_CHECK(glBindTexture(texture.m_target, 0) );
				}
			}
			else if (m_readBackFboSupported)
			{
				const TextureGL& texture = m_textures[_handle.idx];

				if (!bimg::isCompressed(bimg::TextureFormat::Enum(texture.m_textureFormat) ) )
				{
					const uint32_t mipWidth  = bx::max<uint32_t>(1, texture.m_width  >> _mip);
					const uint32_t mipHeight = bx::max<uint32_t>(1, texture.m_height >> _mip);

					Attachment at[1];
					at[0].init(_handle, Access::Read, _layer, 1, _mip);

					FrameBufferGL frameBuffer;
					frameBuffer.create(BX_COUNTOF(at), at);

					GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, frameBuffer.m_fbo[0]) );

					if (texture.m_numLayers > 1)
					{
						GL_CHECK(glFramebufferTextureLayer(
							  GL_FRAMEBUFFER
							, GL_COLOR_ATTACHMENT0
							, texture.m_id
							, at[0].mip
							, _layer
							) );
					}
					else
					{
						GL_CHECK(glFramebufferTexture2D(
							  GL_FRAMEBUFFER
							, GL_COLOR_ATTACHMENT0
							, GL_TEXTURE_2D
							, texture.m_id
							, at[0].mip
							) );
					}

					if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) || m_gles3)
					{
						GL_CHECK(glReadBuffer(GL_COLOR_ATTACHMENT0) );
					}

					GLenum status = GL_FRAMEBUFFER_UNDEFINED;
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
					if (allowEglGlCall() )
#endif
					{
						status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
					}
					if (GL_FRAMEBUFFER_COMPLETE == status)
					{
						GL_CHECK(glReadPixels(
							  0
							, 0
							, mipWidth
							, mipHeight
							, m_readPixelsFmt
							, GL_UNSIGNED_BYTE
							, _data
							) );
					}

					if (GL_FRAMEBUFFER_COMPLETE != status)
					{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
						if (NULL != s_eglFaultScope && allowEglGlCall() )
						{
							s_eglFaultScope->fail(__FILE__, uint16_t(__LINE__), "glCheckFramebufferStatus"
								, status, "framebuffer-status", true);
						}
#endif
					}
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
					if (!allowEglGlCall() )
					{
						for (const GLuint object : frameBuffer.m_fbo)
						{
							releaseEglFailedSetupObject("glDeleteFramebuffers", glDeleteFramebuffers, object);
						}
						return;
					}
#endif
					frameBuffer.destroy();

					GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_currentFbo) );
				}
			}
		}

		void resizeTexture(TextureHandle _handle, uint16_t _width, uint16_t _height, uint8_t _numMips, uint16_t _numLayers) override
		{
			TextureGL& texture = m_textures[_handle.idx];

			uint32_t size = sizeof(uint32_t) + sizeof(TextureCreate);
			const Memory* mem = alloc(size);

			bx::StaticMemoryBlockWriter writer(mem->data, mem->size);
			bx::write(&writer, kChunkMagicTex, bx::ErrorAssert{});

			TextureCreate tc;
			tc.m_width     = _width;
			tc.m_height    = _height;
			tc.m_depth     = 0;
			tc.m_numLayers = _numLayers;
			tc.m_numMips   = _numMips;
			tc.m_format    = TextureFormat::Enum(texture.m_requestedFormat);
			tc.m_cubeMap   = false;
			tc.m_mem       = NULL;
			bx::write(&writer, tc, bx::ErrorAssert{});

			texture.destroy();
			texture.create(_handle.idx, mem, texture.m_flags, 0);

			release(mem);
		}

		void overrideInternal(TextureHandle _handle, uintptr_t _ptr, uint16_t /*_layerIndex*/) override
		{
			m_textures[_handle.idx].overrideInternal(_ptr);
		}

		uintptr_t getInternal(TextureHandle _handle) override
		{
			return uintptr_t(m_textures[_handle.idx].m_id);
		}

		void destroyTexture(TextureHandle _handle) override
		{
			m_textures[_handle.idx].destroy();
		}

		void createFrameBuffer(FrameBufferHandle _handle, uint8_t _num, const Attachment* _attachment) override
		{
			FrameBufferGL& frameBuffer = m_frameBuffers[_handle.idx];
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (0 != m_eglInvalidTextures)
			{
				for (uint8_t ii = 0; ii < _num; ++ii)
				{
					const TextureHandle texture = _attachment[ii].handle;
					if (isValid(texture) && 0 == m_textures[texture.idx].m_id && 0 == m_textures[texture.idx].m_rbo)
					{
						const uint32_t fault = m_textures[texture.idx].m_eglContentFault;
						if (0 != fault)
						{
							frameBuffer.m_eglResourceFault = fault;
							bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=skip-framebuffer-creation framebuffer=%u texture=%u frame=%u\n"
								, fault, _handle.idx, texture.idx, m_eglFrameNum);
							return;
						}
					}
				}
			}
			EglGlFaultScope scope;
			scope.begin(m_glctx, "resource-create-fbo", m_eglFrameNum, UINT16_MAX, _handle.idx, NULL, 0, m_vao);
#endif
			frameBuffer.create(_num, _attachment);
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (const uint32_t fault = scope.finish(); 0 != fault)
			{
				setEglFramebufferContentFault(frameBuffer, fault);
				frameBuffer.destroy();
				frameBuffer.m_eglResourceFault = fault;
				GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_backBufferFbo) );
				bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=discard-incomplete-fbo handle=%u\n", fault, _handle.idx);
			}
#endif
		}

		void createFrameBuffer(FrameBufferHandle _handle, void* _nwh, uint32_t _width, uint32_t _height, TextureFormat::Enum _format, TextureFormat::Enum _depthFormat) override
		{
			BX_UNUSED(_format, _depthFormat);
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			createEglWindowFrameBuffer(_handle, _nwh, _width, _height, 0, 0);
#elif BGFX_USE_WGL
			createWglWindowFrameBuffer(_handle, _nwh, _width, _height, 0);
#else
			uint16_t denseIdx = m_numWindows++;
			m_windows[denseIdx] = _handle;
			m_frameBuffers[_handle.idx].create(denseIdx, _nwh, _width, _height);
#endif
		}

#if BGFX_USE_WGL
		void createWglWindowFrameBuffer(FrameBufferHandle _handle, void* _nwh, uint32_t _width, uint32_t _height, uint32_t _generation)
		{
			FrameBufferGL& fb = m_frameBuffers[_handle.idx];
			fb.m_wglNativeWindow = uintptr_t(_nwh);
			fb.m_wglWindowGeneration = _generation;
			fb.m_swapChain = m_glctx.createSwapChainStatus(_nwh, fb.m_wglOutputFault);
			if (NULL == fb.m_swapChain)
			{
				notifyWglFault(OpenGLFaultAction::FailWindowCreation, fb.m_wglOutputFault, _handle);
				return;
			}
			fb.m_width = _width;
			fb.m_height = _height;
			fb.m_wglTracksClientExtent = 0 != _width && 0 != _height
				&& wglClientExtentMatches((HWND)_nwh, _width, _height);
			fb.m_numTh = 0;
			fb.m_denseIdx = m_numWindows++;
			m_windows[fb.m_denseIdx] = _handle;
			notifyWglFault(OpenGLFaultAction::AttachWindow, 0, _handle);
		}
#endif

#if BGFX_USE_WGL || (BGFX_USE_EGL && BX_PLATFORM_LINUX)
		void resizeWindowFrameBuffer(FrameBufferHandle _handle, uint16_t _width, uint16_t _height) override
		{
			FrameBufferGL& framebuffer = m_frameBuffers[_handle.idx];
#if BGFX_USE_WGL
			if (NULL != framebuffer.m_swapChain && 0 != framebuffer.m_wglWindowGeneration)
#else
			if (NULL != framebuffer.m_swapChain && 0 == framebuffer.m_eglResourceFault
			&&  NativeWindowHandleType::Default == g_platformData.type && !m_glctx.m_contextLost)
#endif
			{
				framebuffer.m_width = _width;
				framebuffer.m_height = _height;
#if BGFX_USE_WGL
				framebuffer.m_wglTracksClientExtent = true;
#endif
			}
		}

		void getWindowFrameBufferExtent(FrameBufferHandle _handle, uint16_t& _width, uint16_t& _height) const
		{
			const FrameBufferGL& framebuffer = m_frameBuffers[_handle.idx];
			if (NULL != framebuffer.m_swapChain)
			{
				_width = framebuffer.m_width;
				_height = framebuffer.m_height;
			}
		}
#endif

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		void createEglWindowFrameBuffer(FrameBufferHandle _handle, void* _nwh, uint32_t _width, uint32_t _height, uint32_t _generation, uint32_t _deferredFault)
		{
			FrameBufferGL& fb = m_frameBuffers[_handle.idx];
			fb.m_eglWindowGeneration = 0 != _generation ? _generation : ++m_eglNextWindowGeneration;
			fb.m_eglNativeWindow = uintptr_t(_nwh);
			int32_t result = EGL_SUCCESS;
			const char* operation = NULL;
			bool restoreFailed = false;
			if (0 == _deferredFault)
			{
				fb.m_swapChain = m_glctx.createSwapChainStatus(_nwh, _width, _height, result, operation, restoreFailed);
			}
			if (NULL == fb.m_swapChain)
			{
				const uint32_t id = 0 != _deferredFault ? _deferredFault : ++s_eglFaultSerial;
				fb.m_eglResourceFault = id;
				if (0 == _deferredFault)
				{
					bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u phase=window-create error=0x%x operation=%s action=reject-window-create window=%u frame=%u window_generation=%u native_window=%" PRIuPTR "\n"
						, id, result, operation, _handle.idx, m_eglFrameNum, fb.m_eglWindowGeneration, fb.m_eglNativeWindow);
				}
				else
				{
					bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=reject-window-create reason=deferred-native-window window=%u frame=%u window_generation=%u\n"
						, id, _handle.idx, m_eglFrameNum, fb.m_eglWindowGeneration);
				}
				notifyEglFault(OpenGLFaultAction::FailWindowCreation, id, _handle);
				if (restoreFailed || EGL_CONTEXT_LOST == result)
				{
					deferMainEglContext(result, "window-create-restore-main", id);
				}
				else if (0 == _deferredFault)
				{
					BGFX_FATAL(!isEglGlStrict(), Fatal::DebugCheck, "%s failed while creating EGL window: 0x%x", operation, result);
				}
				return;
			}
			fb.m_width = _width;
			fb.m_height = _height;
			fb.m_numTh = 0;
			fb.m_eglResourceFault = 0;
			fb.m_denseIdx = m_numWindows++;
			m_windows[fb.m_denseIdx] = _handle;
			notifyEglFault(OpenGLFaultAction::AttachWindow, 0, _handle);
		}
#endif

		void destroyFrameBuffer(FrameBufferHandle _handle) override
		{
			if (m_fbh.idx == _handle.idx)
			{
				m_fbh = BGFX_INVALID_HANDLE;
			}

			FrameBufferGL& fb = m_frameBuffers[_handle.idx];
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			const GLuint names[2] = { fb.m_fbo[0], fb.m_fbo[1] };
			EglGlFaultScope scope;
			if (0 != names[0])
			{
				scope.begin(m_glctx, "resource-destroy-fbo", m_eglFrameNum, UINT16_MAX, _handle.idx, NULL, names[0], m_vao);
			}
#endif
			uint16_t denseIdx = fb.destroy();
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (const uint32_t id = scope.finish(); 0 != id)
			{
				glDeleteFramebuffers(0 == names[1] ? 1 : 2, names);
				const GLenum finalError = glGetError();
				bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=retry-fbo-delete result=0x%x fbo=%u\n"
					, id, finalError, names[0]);
			}
#endif
			if (UINT16_MAX != denseIdx)
			{
				--m_numWindows;
				if (m_numWindows > 1)
				{
					FrameBufferHandle handle = m_windows[m_numWindows];
					m_windows[m_numWindows]  = {kInvalidHandle};
					if (m_numWindows != denseIdx)
					{
						m_windows[denseIdx] = handle;
						m_frameBuffers[handle.idx].m_denseIdx = denseIdx;
					}
				}
			}
		}

		void createUniform(UniformHandle _handle, UniformType::Enum _type, uint16_t _num, const char* _name) override
		{
			if (NULL != m_uniforms[_handle.idx])
			{
				bx::free(g_allocator, m_uniforms[_handle.idx]);
			}

			const uint32_t size = bx::alignUp(g_uniformTypeSize[_type]*_num, 16);
			void* data = bx::alloc(g_allocator, size);
			bx::memSet(data, 0, size);
			m_uniforms[_handle.idx] = data;
			m_uniformReg.add(_handle, _name);
		}

		void destroyUniform(UniformHandle _handle) override
		{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			clearEglRejectedUniform(_handle.idx, UINT32_MAX);
#endif
			bx::free(g_allocator, m_uniforms[_handle.idx]);
			m_uniforms[_handle.idx] = NULL;
			m_uniformReg.remove(_handle);
		}

		void requestScreenShot(FrameBufferHandle _handle, const char* _filePath) override
		{
			SwapChainGL* swapChain = NULL;
			uint32_t width  = m_resolution.width;
			uint32_t height = m_resolution.height;

			if (isValid(_handle) )
			{
				const FrameBufferGL& frameBuffer = m_frameBuffers[_handle.idx];
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				if (m_eglReplayFault && (pending(_handle) || m_eglReplayBlockedTarget[_handle.idx]))
				{
					notifyEglFault(OpenGLFaultAction::FailScreenshot, m_eglReplayFault, _handle, _filePath);
					return;
				}
				if (frameBuffer.m_eglFrameFailed || 0 != frameBuffer.m_eglResourceFault)
				{
					const uint32_t id = 0 != frameBuffer.m_eglResourceFault ? frameBuffer.m_eglResourceFault : frameBuffer.m_eglLastWindowFault;
					bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=skip-window-screenshot window=%u\n"
						, id, _handle.idx);
					notifyEglFault(OpenGLFaultAction::FailScreenshot, id, _handle, _filePath);
					return;
				}
#endif
#if BGFX_USE_WGL
				if (const uint32_t fault = frameBuffer.wglOutputFault(m_wglFrame); 0 != fault)
				{
					notifyWglFault(OpenGLFaultAction::FailScreenshot, fault, _handle, _filePath);
					return;
				}
#endif
				swapChain = frameBuffer.m_swapChain;
				width  = frameBuffer.m_width;
				height = frameBuffer.m_height;
			}
#if BGFX_USE_WGL
			else if (0 != m_wglMainOutputFault)
			{
				notifyWglFault(OpenGLFaultAction::FailScreenshot, m_wglMainOutputFault, _handle, _filePath);
				return;
			}
#endif

			if (0 == width
			||  0 == height)
			{
				BX_TRACE("Unable to capture screenshot %s.", _filePath);
				notifyScreenshotFailure(_handle, _filePath);
				return;
			}

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			const uint32_t outputFault = 0 != m_eglFrameResourceFault || isValid(_handle) ? m_eglFrameResourceFault : m_eglMainOutputFault;
			if (0 != outputFault)
			{
				bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=skip-screenshot\n", outputFault);
				notifyEglFault(OpenGLFaultAction::FailScreenshot, outputFault, _handle, _filePath);
				return;
			}
#endif
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (NULL == swapChain && !bindMainEglContext("screenshot-make-current") )
			{
				notifyEglFault(OpenGLFaultAction::FailScreenshot, m_eglMainBindFault, _handle, _filePath);
				return;
			}
			const int32_t bindError = NULL != swapChain ? m_glctx.makeCurrentStatus(swapChain) : EGL_SUCCESS;
			if (EGL_SUCCESS != bindError)
			{
				uint32_t id = retireEglContext(bindError, _handle, "screenshot-make-current");
				if (0 == id)
				{
					id = ++s_eglFaultSerial;
					bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u phase=screenshot operation=eglMakeCurrent error=0x%x action=discard-screenshot window=%u frame=%u actualContext=%p expectedContext=%p\n"
						, id, bindError, _handle.idx, m_eglFrameNum, m_glctx.currentContext(), m_glctx.contextFor(swapChain)
						);
					bindMainEglContext("screenshot-restore-main");
				}
				notifyEglFault(OpenGLFaultAction::FailScreenshot, id, _handle, _filePath);
				return;
			}

			EglGlFaultScope scope;
			scope.begin(m_glctx, "screenshot", m_eglFrameNum, UINT16_MAX, _handle.idx, swapChain
				, NULL != swapChain ? 0 : m_backBufferFbo, m_vao);
#elif BGFX_USE_WGL
			if (!m_glctx.makeCurrent(swapChain) )
			{
				const uint32_t fault = m_glctx.bindFault(swapChain);
				bindMainWglContext();
				notifyWglFault(OpenGLFaultAction::FailScreenshot, fault, _handle, _filePath);
				return;
			}
#else
			m_glctx.makeCurrent(swapChain);
#endif
#if BGFX_USE_EGL || BGFX_USE_WGL
			GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, NULL != swapChain ? 0 : m_backBufferFbo) );
#endif

			uint32_t length = width*height*4;
			uint8_t* data = (uint8_t*)bx::alloc(g_allocator, length);

			GL_CHECK(glReadPixels(0
				, 0
				, width
				, height
				, m_readPixelsFmt
				, GL_UNSIGNED_BYTE
				, data
				) );

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			const uint32_t fault = scope.finish();
			const bool restored = bindMainEglContext("screenshot-restore-main");
			if (0 != fault || !restored)
			{
				bx::free(g_allocator, data);
				const uint32_t id = 0 != fault ? fault : m_eglFrameResourceFault;
				bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=discard-screenshot context-restored=%u\n", id, uint32_t(restored) );
				notifyEglFault(OpenGLFaultAction::FailScreenshot, id, _handle, _filePath);
				return;
			}
#elif BGFX_USE_WGL
			if (!bindMainWglContext() )
			{
				bx::free(g_allocator, data);
				notifyWglFault(OpenGLFaultAction::FailScreenshot, m_glctx.bindFault(), _handle, _filePath);
				return;
			}
#elif BGFX_USE_EGL
			m_glctx.makeCurrent(NULL);
#endif

			TextureFormat::Enum format = TextureFormat::BGRA8;

			if (GL_RGBA == m_readPixelsFmt)
			{
				format = TextureFormat::RGBA8;
			}

			g_callback->screenShot(_filePath
				, width
				, height
				, width*4
				, format
				, data
				, length
				, true
				);
			bx::free(g_allocator, data);
		}

		void updateViewName(ViewId _id, const char* _name) override
		{
			bx::strCopy(&s_viewName[_id][BGFX_CONFIG_MAX_VIEW_NAME_RESERVED]
				, BX_COUNTOF(s_viewName[0])-BGFX_CONFIG_MAX_VIEW_NAME_RESERVED
				, _name
				);
		}

		void updateUniform(uint16_t _loc, const void* _data, uint32_t _size) override
		{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (0 != m_eglRejectedUniformCount)
			{
				clearEglRejectedUniform(_loc, _size);
			}
#endif
			bx::memCopy(m_uniforms[_loc], _data, _size);
		}

		void invalidateOcclusionQuery(OcclusionQueryHandle _handle) override
		{
			m_occlusionQuery.invalidate(_handle);
		}

		void setMarker(const char* _marker, uint16_t _len) override
		{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (glInsertEventMarker == stubInsertEventMarker)
			{
				return;
			}
#endif
			GL_OPTIONAL_CHECK(Annotation, glInsertEventMarker(_len, _marker) );
		}

		virtual void setName(Handle _handle, const char* _name, uint16_t _len) override
		{
			const uint16_t len = bx::min<uint16_t>(_len, 0 < m_maxLabelLen ? m_maxLabelLen - 1 : 0);
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (glObjectLabel == stubObjectLabel)
			{
				return;
			}
			// Resource names can be executed before submit has opened a rendering scope.
			EglGlFaultScope annotation;
			if (NULL == s_eglFaultScope)
			{
				annotation.begin(m_glctx, "resource-annotation", m_eglFrameNum, UINT16_MAX, UINT16_MAX, NULL, m_currentFbo, m_vao);
			}
#endif

			switch (_handle.type)
			{
			case Handle::IndexBuffer:
				GL_OPTIONAL_CHECK(Annotation, glObjectLabel(GL_BUFFER, m_indexBuffers[_handle.idx].m_id, len, _name) );
				break;

			case Handle::Shader:
				GL_OPTIONAL_CHECK(Annotation, glObjectLabel(GL_SHADER, m_shaders[_handle.idx].m_id, len, _name) );
				break;

			case Handle::Texture:
				{
					const TextureGL& texture = m_textures[_handle.idx];
					if (0 != texture.m_id)
					{
						GL_OPTIONAL_CHECK(Annotation, glObjectLabel(GL_TEXTURE, texture.m_id, len, _name) );
					}
					else if (0 != texture.m_rbo)
					{
						GL_OPTIONAL_CHECK(Annotation, glObjectLabel(GL_RENDERBUFFER, texture.m_rbo, len, _name) );
					}
				}
				break;

			case Handle::VertexBuffer:
				GL_OPTIONAL_CHECK(Annotation, glObjectLabel(GL_BUFFER, m_vertexBuffers[_handle.idx].m_id, len, _name) );
				break;

			default:
				BX_ASSERT(false, "Invalid handle type?! %d", _handle.type);
				break;
			}
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (const uint32_t pending = annotation.finish(); 0 != pending)
			{
				m_eglPendingAnnotationFault = pending;
			}
#endif
		}

		void submitBlit(BlitState& _bs, uint16_t _view);

		void submitUniformCache(UniformCacheState& _ucs, uint16_t _view);

		void submit(Frame* _render, const ClearQuad& _clearQuad, const MipGen& _mipGen, TextVideoMemBlitter& _textVideoMemBlitter) override;

		void dbgTextRenderBegin(TextVideoMemBlitter& _blitter) override
		{
			ProgramGL& program = m_program[_blitter.m_program.idx];
			if (0 == program.m_id)
			{
				return;
			}
			uint32_t width  = m_resolution.width;
			uint32_t height = m_resolution.height;

			GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_backBufferFbo) );
			GL_CHECK(glViewport(0, 0, width, height) );

			GL_CHECK(glDisable(GL_SCISSOR_TEST) );
			GL_CHECK(glDisable(GL_STENCIL_TEST) );
			GL_CHECK(glDisable(GL_DEPTH_TEST) );
			GL_CHECK(glDepthFunc(GL_ALWAYS) );
			GL_CHECK(glDisable(GL_CULL_FACE) );
			GL_CHECK(glDisable(GL_BLEND) );
			GL_CHECK(glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE) );

			setProgram(program.m_id);
			setUniform1i(program.m_sampler[0], 0);

			float proj[16];
			bx::mtxOrtho(proj, 0.0f, (float)width, (float)height, 0.0f, 0.0f, 1000.0f, 0.0f, g_caps.homogeneousDepth);

			const float indirectArgBase[4] = { 0.0f, 0.0f, 0.0f, (float)height };

			for (uint32_t ii = 0; ii < program.m_numPredefined; ++ii)
			{
				const PredefinedUniform& predefined = program.m_predefined[ii];

				switch (predefined.m_type)
				{
				case PredefinedUniform::ModelViewProj:
					setUniformMatrix4fv(predefined.m_loc, 1, GL_FALSE, proj);
					break;

				case PredefinedUniform::IndirectArgBase:
					setUniform4fv(predefined.m_loc, 1, indirectArgBase);
					break;

				default:
					break;
				}
			}

			GL_CHECK(glActiveTexture(GL_TEXTURE0) );
			GL_CHECK(glBindTexture(GL_TEXTURE_2D, m_textures[_blitter.m_texture.idx].m_id) );

			if (m_samplerObjectSupport)
			{
				GL_CHECK(glBindSampler(0, 0) );
			}
		}

		void dbgTextRender(TextVideoMemBlitter& _blitter, uint32_t _numIndices) override
		{
			ProgramGL& program = m_program[_blitter.m_program.idx];
			const uint32_t numVertices = _numIndices*4/6;
			if (0 < numVertices && 0 != program.m_id)
			{
				m_indexBuffers[_blitter.m_ib->handle.idx].update(0, _numIndices*2, _blitter.m_ib->data);
				m_vertexBuffers[_blitter.m_vb->handle.idx].update(0, numVertices*_blitter.m_layout.m_stride, _blitter.m_vb->data);

				VertexBufferGL& vb = m_vertexBuffers[_blitter.m_vb->handle.idx];
				GL_CHECK(glBindBuffer(GL_ARRAY_BUFFER, vb.m_id) );

				IndexBufferGL& ib = m_indexBuffers[_blitter.m_ib->handle.idx];
				GL_CHECK(glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib.m_id) );

				program.bindAttributesBegin();
				program.bindAttributes(_blitter.m_layout, 0);
				program.bindAttributesEnd();

				GL_CHECK(glDrawElements(GL_TRIANGLES
					, _numIndices
					, GL_UNSIGNED_SHORT
					, (void*)0
					) );
			}
		}

		void dbgTextRenderEnd(TextVideoMemBlitter& /*_blitter*/) override
		{
		}

		void updateResolution(const Resolution& _resolution)
		{
			float maxAnisotropy = !!(_resolution.reset & BGFX_RESET_MAXANISOTROPY)
				? m_maxAnisotropyDefault
				: 0.0f
				;

			if (m_maxAnisotropy != maxAnisotropy)
			{
				m_maxAnisotropy = maxAnisotropy;
				invalidateCache();
			}

			if (s_extension[Extension::ARB_depth_clamp].m_supported)
			{
				if (!!(_resolution.reset & BGFX_RESET_DEPTH_CLAMP) )
				{
					GL_CHECK(glEnable(GL_DEPTH_CLAMP) );
				}
				else
				{
					GL_CHECK(glDisable(GL_DEPTH_CLAMP) );
				}
			}

			const uint32_t maskFlags = ~(0
				| BGFX_RESET_MAXANISOTROPY
				| BGFX_RESET_DEPTH_CLAMP
				| BGFX_RESET_SUSPEND
				);

			const bool changed = m_resolution.width != _resolution.width
			||  m_resolution.height           !=  _resolution.height
			|| (m_resolution.reset&maskFlags) != (_resolution.reset&maskFlags);
			if (changed)
			{
				uint32_t flags = _resolution.reset & (~BGFX_RESET_INTERNAL_FORCE);

				m_resolution = _resolution;
				m_resolution.reset = flags;

				m_textVideoMem.resize(false, _resolution.width, _resolution.height);
				m_textVideoMem.clear();

				setRenderContextSize(m_resolution);
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				if (m_glctx.m_contextLost || 0 != m_eglFrameResourceFault)
				{
					return;
				}
#endif
				updateCapture();

#if !(BGFX_USE_EGL && BX_PLATFORM_LINUX)
				for (uint32_t ii = 0; ii < BX_COUNTOF(m_frameBuffers); ++ii)
				{
					m_frameBuffers[ii].postReset();
				}

				m_currentFbo = 0;

				GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_currentFbo) );
#endif
			}
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (!changed && 0 != m_eglMsaaSetupFault)
			{
				refreshEglMainMsaa(m_resolution);
				if (m_glctx.m_contextLost || 0 != m_eglFrameResourceFault)
				{
					return;
				}
			}
			if (changed || m_eglFramebufferRefreshPending)
			{
				refreshEglFramebuffers(changed);
			}
#endif
		}

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		void refreshEglFramebuffers(bool _reset)
		{
			m_eglFramebufferRefreshPending = false;
			for (uint32_t ii = 0; ii < BX_COUNTOF(m_frameBuffers); ++ii)
			{
				FrameBufferGL& fb = m_frameBuffers[ii];
				const uint32_t previous = fb.m_eglResourceFault;
				if (0 == fb.m_fbo[0] || (!_reset && 0 == previous))
				{
					continue;
				}

				EglGlFaultScope refresh;
				refresh.begin(m_glctx, "framebuffer-refresh", m_eglFrameNum, UINT16_MAX,
					uint16_t(ii), NULL, fb.m_fbo[0], m_vao);
				fb.postReset();
				const uint32_t fault = refresh.finish();
				fb.m_eglResourceFault = fault;
				if (0 != fault)
				{
					m_eglFramebufferRefreshPending = true;
					setEglFramebufferContentFault(fb, fault);
					if (m_glctx.m_contextLost)
					{
						return;
					}
				}
				else if (0 != previous)
				{
					bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=resume-framebuffer-refresh framebuffer=%u frame=%u\n"
						, previous, ii, m_eglFrameNum);
				}
			}

			const GLuint target = _reset ? 0 : m_backBufferFbo;
			EglGlFaultScope restore;
			restore.begin(m_glctx, "framebuffer-refresh-restore", m_eglFrameNum, UINT16_MAX,
				UINT16_MAX, NULL, target, m_vao);
			GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, target) );
			if (const uint32_t fault = restore.finish(); 0 != fault)
			{
				suppressEglFrameOutput(fault);
				return;
			}
			m_currentFbo = target;
		}
#endif

		void setShaderUniform4f(uint8_t /*_flags*/, uint32_t _regIndex, const void* _val, uint32_t _numRegs)
		{
			setUniform4fv(_regIndex
				, _numRegs
				, (const GLfloat*)_val
				);
		}

		void setShaderUniform4x4f(uint8_t /*_flags*/, uint32_t _regIndex, const void* _val, uint32_t _numRegs)
		{
			setUniformMatrix4fv(_regIndex
				, _numRegs
				, GL_FALSE
				, (const GLfloat*)_val
				);
		}

		void resolveFrameBuffer(FrameBufferHandle _fbh)
		{
			if (isValid(m_fbh)
			&&  m_fbh.idx != _fbh.idx
			&&  m_rtMsaa)
			{
				FrameBufferGL& frameBuffer = m_frameBuffers[m_fbh.idx];
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				EglGlFaultScope fault;
				fault.begin(m_glctx, "resolve-target", m_eglFrameNum, m_eglView, m_fbh.idx
					, frameBuffer.m_swapChain, m_currentFbo, m_vao);
#endif
				frameBuffer.resolve();
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				if (const uint32_t id = fault.finish(); 0 != id)
				{
					m_rtMsaa = false;
					m_fbDiscard = BGFX_CLEAR_NONE;
					setEglFramebufferContentFault(frameBuffer, id);
					GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_currentFbo) );
					return;
				}
#endif
#if BGFX_USE_EGL
				if (0 != frameBuffer.m_fbo[1])
				{
					GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_currentFbo) );
				}
#endif
				m_rtMsaa = false;
			}
		}

		void discardFrameBuffer()
		{
			if (isValid(m_fbh)
			&&  BGFX_CLEAR_NONE != m_fbDiscard)
			{
				FrameBufferGL& fb = m_frameBuffers[m_fbh.idx];
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				EglGlFaultScope fault;
				fault.begin(m_glctx, "discard", m_eglFrameNum, m_eglView, m_fbh.idx, fb.m_swapChain, m_currentFbo, m_vao);
#endif
				fb.discard(m_fbDiscard);
				m_fbDiscard = BGFX_CLEAR_NONE;
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				if (const uint32_t id = fault.finish(); 0 != id)
				{
					bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=skip-discard frame=%u\n", id, m_eglFrameNum);
				}
#endif
			}
		}

		void createVertexArray(bool _swapChain)
		{
			if (m_vaoSupport)
			{
				GL_CHECK(glGenVertexArrays(1, &m_vao) );
				GL_CHECK(glBindVertexArray(m_vao) );
				m_vaoOnSwapChain = _swapChain;
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				void* context = m_glctx.currentContext();
				m_eglVaoContext = context;
				recordEglGlState("create-vao", context, context, m_vao);
#endif
			}
		}

		void destroyVertexArray()
		{
			if (0 != m_vao)
			{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				void* context = m_glctx.currentContext();
				recordEglGlState("delete-vao", context, m_eglVaoContext, m_vao);
				if (context == m_eglVaoContext && !m_glctx.m_contextLost)
#endif
				{
					GL_CHECK(glDeleteVertexArrays(1, &m_vao) );
				}
				m_vao = 0;
			}
			m_vaoOnSwapChain = false;
		}

		bool restoreDefaultContext()
		{
			// Shared EGL contexts still have separate vertex array namespaces.
			const bool replaceVao = m_vaoOnSwapChain;
			if (replaceVao)
			{
				destroyVertexArray();
			}
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (!bindMainEglContext("restore-main") )
			{
				return false;
			}
#elif BGFX_USE_WGL
			if (!bindMainWglContext() )
			{
				return false;
			}
#else
			m_glctx.makeCurrent(NULL);
#endif
			if (replaceVao && 0 == m_vao)
			{
				createVertexArray(false);
			}
			return true;
		}

#if BGFX_USE_WGL
		bool bindMainWglContext()
		{
			if (m_glctx.makeCurrent() )
			{
				return true;
			}
			m_needPresent = false;
			m_wglMainOutputFault = m_glctx.bindFault();
			return false;
		}

		void notifyWglFault(OpenGLFaultAction _action, uint32_t _fault, FrameBufferHandle _handle, const char* _shot = NULL) const
		{
			const FrameBufferGL* fb = isValid(_handle) ? &m_frameBuffers[_handle.idx] : NULL;
			notifyOpenGLFault({ _action, _fault, m_wglFrame, m_wglView, _handle.idx
				, NULL != fb ? fb->m_wglNativeWindow : uintptr_t(g_platformData.nwh)
				, NULL != fb ? fb->m_wglWindowGeneration : 0, _shot, NULL
				});
		}
#endif

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		void notifyEglFault(OpenGLFaultAction _action, uint32_t _id, FrameBufferHandle _handle
			, const char* _screenshot = NULL, const void* _readback = NULL) const
		{
			const FrameBufferGL* fb = isValid(_handle) ? &m_frameBuffers[_handle.idx] : NULL;
			const OpenGLFault status =
			{
				_action, _id, m_eglFrameNum, m_eglView, _handle.idx,
				NULL != fb ? fb->m_eglNativeWindow : 0,
				NULL != fb ? fb->m_eglWindowGeneration : 0,
				_screenshot, _readback,
			};
			notifyOpenGLFault(status);
		}

		void failEglReadback(uint32_t _id, const void* _destination) const
		{
			bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=discard-readback frame=%u\n", _id, m_eglFrameNum);
			notifyEglFault(OpenGLFaultAction::FailReadback, _id, BGFX_INVALID_HANDLE, NULL, _destination);
		}

		void suppressEglMainOutput(uint32_t _fault)
		{
			m_eglMainOutputFault = _fault;
			m_needPresent = false;
			bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=skip-main-output frame=%u\n", _fault, m_eglFrameNum);
		}

		void suppressEglFrameOutput(uint32_t _fault)
		{
			m_eglFrameResourceFault = _fault;
			m_needPresent = false;
			for (uint32_t ii = 1; ii < m_numWindows; ++ii)
			{
				m_frameBuffers[m_windows[ii].idx].m_needPresent = false;
			}
			if (m_eglFrameDropTrace.shouldTrace(_fault, m_eglFrameNum))
			{
				bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=skip-frame frame=%u\n", _fault, m_eglFrameNum);
			}
			notifyEglFault(OpenGLFaultAction::DropFrame, _fault, BGFX_INVALID_HANDLE);
		}

		void setEglFramebufferContentFault(const FrameBufferGL& _fb, uint32_t _fault)
		{
			for (uint8_t ii = 0; ii < _fb.m_numTh; ++ii)
			{
				const Attachment& at = _fb.m_attachment[ii];
				TextureGL& texture = m_textures[at.handle.idx];
				if (0 != _fault || (0 == at.mip && 0 == at.layer && 1 == texture.m_numMips && !texture.isLayered()
				&& !bimg::isDepth(bimg::TextureFormat::Enum(texture.m_textureFormat)) ) )
				{
					setEglTextureContentFault(texture, _fault);
				}
			}
		}

		void setEglTextureContentFault(TextureGL& _texture, uint32_t _fault)
		{
			setEglContentFault(_texture.m_eglContentFault, _fault, m_eglInvalidTextures);
		}

		static void setEglContentFault(uint32_t& _current, uint32_t _fault, uint32_t& _count)
		{
			if (0 == _current && 0 != _fault)
			{
				++_count;
			}
			else if (0 != _current && 0 == _fault)
			{
				--_count;
			}
			_current = _fault;
		}

		static bool pending(Handle _h)
		{
			return kInvalidHandle != _h.idx && eglIsResourcePending(_h);
		}

		void clearEglRejectedUniform(uint16_t _handle, uint32_t _size)
		{
			EglRejectedUniform& value = m_eglRejectedUniforms[_handle];
			if (0 != value.fault && _size >= value.size)
			{
				--m_eglRejectedUniformCount;
				value = {};
			}
		}

		template <typename ItemT>
		void rejectEglItemUniforms(const ItemT& _item, Frame* _frame, uint32_t _fault)
		{
			UniformBuffer* uniforms = _frame->m_uniformBuffer[_item.m_uniformIdx];
			uniforms->reset(_item.m_uniformBegin);
			while (uniforms->getPos() < _item.m_uniformEnd)
			{
				const uint32_t opcode = uniforms->read();
				if (UniformType::End == opcode) break;
				uint8_t type;
				uint16_t loc, num, copy;
				UniformBuffer::decodeOpcode(opcode, type, loc, num, copy);
				const uint32_t size = g_uniformTypeSize[type] * num;
				if (type < UniformType::Count)
				{
					EglRejectedUniform& value = m_eglRejectedUniforms[loc];
					if (0 == value.fault) ++m_eglRejectedUniformCount;
					value = { _fault, bx::max(value.size, size) };
				}
				uniforms->read(size);
			}
		}

		uint32_t eglRejectedProgramUniform(ProgramHandle _program) const
		{
			UniformBuffer* constants = m_program[_program.idx].m_constantBuffer;
			if (NULL == constants) return 0;
			constants->reset();
			for (uint32_t op = constants->read(); UniformType::End != op; op = constants->read())
			{
				uint8_t type;
				uint16_t ignore, num, copy;
				UniformBuffer::decodeOpcode(op, type, ignore, num, copy);
				if (copy)
				{
					constants->read(g_uniformTypeSize[type] * num);
				}
				else
				{
					UniformHandle handle;
					bx::memCopy(&handle, constants->read(sizeof(handle)), sizeof(handle));
					if (uint32_t fault = m_eglRejectedUniforms[handle.idx].fault; 0 != fault) return fault;
				}
				constants->read(); // GL uniform location.
			}
			return 0;
		}

		bool eglPendingItem(const RenderItem& item, bool compute, ProgramHandle program, const RenderBind& bindings, Frame* frame) const
		{
			if (pending(program)) return true;
			// A linked program no longer reads shader objects, but its uniform stream
			// can reference handles even when this draw submitted no uniform updates.
			UniformBuffer* constants = isValid(program) ? m_program[program.idx].m_constantBuffer : NULL;
			if (NULL != constants)
			{
				constants->reset();
				for (uint32_t op; UniformType::End != (op = constants->read()); )
				{
					uint8_t type;
					uint16_t loc, num, copy;
					UniformBuffer::decodeOpcode(op, type, loc, num, copy);
					if (copy) constants->read(g_uniformTypeSize[type]*num);
					else
					{
						UniformHandle handle;
						bx::memCopy(&handle, constants->read(sizeof(handle)), sizeof(handle));
						if (pending(handle)) return true;
					}
					constants->read(); // GL uniform location.
				}
			}
			for (const Binding& b : bindings.m_bind)
			{
				if (kInvalidHandle == b.m_idx) continue;
				switch (b.m_type)
				{
				case Binding::Image:
				case Binding::Texture: if (pending(TextureHandle{b.m_idx})) return true; break;
				case Binding::VertexBuffer: if (pending(VertexBufferHandle{b.m_idx})) return true; break;
				case Binding::IndexBuffer: if (pending(IndexBufferHandle{b.m_idx})) return true; break;
				}
			}
			const auto& d = item.draw;
			const auto& c = item.compute;
			const auto indirect = compute ? c.m_indirectBuffer : d.m_indirectBuffer;
			if (pending(indirect) || pending(VertexBufferHandle{indirect.idx})) return true;
			if (!compute)
			{
				if (pending(d.m_indexBuffer) || pending(d.m_numIndirectBuffer) || pending(d.m_instanceDataBuffer) || pending(d.m_occlusionQuery)) return true;
				if (UINT32_MAX != d.m_streamMask)
				{
					for (BitMaskToIndexIteratorT it(d.m_streamMask); !it.isDone(); it.next())
					{
						const Stream& stream = d.m_stream[it.idx];
						if (pending(stream.m_handle) || pending(stream.m_layoutHandle)) return true;
						if (isValid(stream.m_handle) && !isValid(stream.m_layoutHandle)
						&& pending(m_vertexBuffers[stream.m_handle.idx].m_layoutHandle)) return true;
					}
				}
			}
			const uint32_t begin = compute ? c.m_uniformBegin : d.m_uniformBegin;
			const uint32_t end = compute ? c.m_uniformEnd : d.m_uniformEnd;
			if (begin < end)
			{
				UniformBuffer* uniforms = frame->m_uniformBuffer[compute ? c.m_uniformIdx : d.m_uniformIdx];
				uniforms->reset(begin);
				while (uniforms->getPos() < end)
				{
					const uint32_t op = uniforms->read();
					if (UniformType::End == op) break;
					uint8_t type;
					uint16_t loc, num, copy;
					UniformBuffer::decodeOpcode(op, type, loc, num, copy);
					if (type < UniformType::Count && pending(UniformHandle{loc})) return true;
					uniforms->read(g_uniformTypeSize[type]*num);
				}
			}
			return false;
		}

		void eglSkipWrites(const RenderBind& bindings, uint32_t fault)
		{
			for (const Binding& b : bindings.m_bind)
			{
				if (kInvalidHandle == b.m_idx || Access::Read == Access::Enum(b.m_access)) continue;
				switch (b.m_type)
				{
				case Binding::Image: setEglTextureContentFault(m_textures[b.m_idx], fault); break;
				case Binding::IndexBuffer: setEglContentFault(m_indexBuffers[b.m_idx].m_replayWriteFault, fault, m_eglInvalidBufferCount); break;
				case Binding::VertexBuffer: setEglContentFault(m_vertexBuffers[b.m_idx].m_replayWriteFault, fault, m_eglInvalidBufferCount); break;
				}
			}
		}

		template <typename ItemT>
		void rejectEglItemSetup(const ItemT& _item, Frame* _frame, const RenderBind& _bind, uint16_t _view, const char* _operation)
		{
			const uint32_t fault = m_eglViewFault.m_fault;
			m_eglViewFault.m_rejectedSetup = false;
			m_eglViewFault.m_fault = 0;
			rejectEglItemUniforms(_item, _frame, fault);
			eglSkipWrites(_bind, fault);
			m_eglDrawRecovery[_view] = { fault, m_eglFrameNum, m_eglViewFault.m_generation, m_eglViewFault.m_window };
			m_uniformStateCache.invalidateValues();
			if (m_eglDrawSetupTrace[_view].shouldTrace(fault, m_eglFrameNum))
			{
				bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=skip-%s view=%u frame=%u window=%u cache=invalidated\n"
					, fault, _operation, _view, m_eglFrameNum, m_fbh.idx);
			}
		}

		struct EglBufferDependency
		{
			uint32_t fault = 0;
			bool missing = false;
		};

		EglBufferDependency eglInvalidBuffers(const RenderItem& item, bool compute, const RenderBind& bindings) const
		{
			auto check = [](const auto& buffer, bool read)
			{
				const bool missing = 0 == buffer.m_id;
				return EglBufferDependency{read || missing ? buffer.m_replayWriteFault : 0, missing};
			};
			auto vb = [&](uint16_t i, bool read = true)
			{
				return i == kInvalidHandle ? EglBufferDependency{} : check(m_vertexBuffers[i], read);
			};
			auto ib = [&](uint16_t i, bool read = true)
			{
				return i == kInvalidHandle ? EglBufferDependency{} : check(m_indexBuffers[i], read);
			};
			for (const Binding& b : bindings.m_bind)
			{
				const bool read = Access::Write != Access::Enum(b.m_access);
				if (Binding::VertexBuffer == b.m_type)
				{
					if (const EglBufferDependency dep = vb(b.m_idx, read); 0 != dep.fault) return dep;
				}
				else if (Binding::IndexBuffer == b.m_type)
				{
					if (const EglBufferDependency dep = ib(b.m_idx, read); 0 != dep.fault) return dep;
				}
			}
			const RenderDraw& d = item.draw;
			if (compute) return vb(item.compute.m_indirectBuffer.idx);
			const EglBufferDependency faults[] = {vb(d.m_indirectBuffer.idx), vb(d.m_instanceDataBuffer.idx), ib(d.m_indexBuffer.idx), ib(d.m_numIndirectBuffer.idx)};
			for (const EglBufferDependency& dep : faults)
				if (0 != dep.fault) return dep;
			if (UINT32_MAX != d.m_streamMask)
				for (BitMaskToIndexIteratorT it(d.m_streamMask); !it.isDone(); it.next())
					if (const EglBufferDependency dep = vb(d.m_stream[it.idx].m_handle.idx); 0 != dep.fault) return dep;
			return {};
		}

		uint32_t eglInvalidInput(const RenderBind& _bindings) const
		{
			if (0 == m_eglInvalidTextures)
			{
				return 0;
			}
			for (const Binding& binding : _bindings.m_bind)
			{
				if (kInvalidHandle != binding.m_idx
				&& (Binding::Texture == binding.m_type || Binding::Image == binding.m_type))
				{
					const TextureGL& texture = m_textures[binding.m_idx];
					if (0 != texture.m_eglContentFault
					&& (Binding::Texture == binding.m_type || 0 == texture.m_id
						|| Access::Write != Access::Enum(binding.m_access)))
					{
						return texture.m_eglContentFault;
					}
				}
			}
			return 0;
		}

		uint32_t eglInvalidBlit(const BlitItem& _item) const
		{
			const TextureGL& src = m_textures[_item.m_src.idx];
			const TextureGL& dst = m_textures[_item.m_dst.idx];
			const uint32_t dstFault = 0 == dst.m_id ? dst.m_eglContentFault : 0;
			const uint32_t fault = 0 != dstFault ? dstFault : src.m_eglContentFault;
			if (0 != fault)
			{
				bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=%s source=%u destination=%u frame=%u\n"
					, fault, 0 != dstFault ? "skip-dependent-blit-destination" : "skip-dependent-blit"
					, _item.m_src.idx, _item.m_dst.idx, m_eglFrameNum);
			}
			return fault;
		}

		void beginEglView(FrameBufferHandle _fbh)
		{
			if (NULL == s_eglFaultScope)
			{
				FrameBufferGL* fb = isValid(_fbh) ? &m_frameBuffers[_fbh.idx] : NULL;
				const SwapChainGL* swapChain = NULL != fb ? fb->m_swapChain : NULL;
				m_eglViewClearedColor = false;
				m_eglLastBindings = NULL;
				m_eglViewFault.begin(m_glctx, NULL != swapChain ? "window-view" : "main-view"
					, m_eglFrameNum, m_eglView, _fbh.idx, swapChain, m_currentFbo, m_vao
					, NULL != swapChain ? fb->m_eglWindowGeneration : 0);
				bool& installed = NULL != swapChain ? fb->m_eglDebugCallback : m_eglMainDebugCallback;
				if (allowEglGlCall() && !installed && m_eglViewFault.m_precise
				&& s_extension[Extension::KHR_debug].m_supported && NULL != glDebugMessageCallback)
				{
					GL_CHECK_I(glEnable(GL_DEBUG_OUTPUT) );
					GL_CHECK_I(glDebugMessageCallback(debugProcCb, NULL) );
					installed = true;
				}
			}
		}

		void finishEglView()
		{
			const bool hadScope = s_eglFaultScope == &m_eglViewFault;
			const uint32_t fault = m_eglViewFault.finish();
			FrameBufferGL* fb = hadScope && isValid(m_fbh) ? &m_frameBuffers[m_fbh.idx] : NULL;
			if (hadScope && 0 == fault && m_eglViewFault.m_acceptedItem)
			{
				EglDrawRecovery& recovery = m_eglDrawRecovery[m_eglView];
				if (0 != recovery.fault && m_eglFrameNum != recovery.frame
				&&  m_eglViewFault.m_window == recovery.window
				&&  m_eglViewFault.m_generation == recovery.generation)
				{
					if (m_eglDrawRecoveryTrace[m_eglView].shouldTrace(recovery.fault, m_eglFrameNum))
					{
						bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=resume-view-draws view=%u frame=%u window=%u window_generation=%u\n"
							, recovery.fault, m_eglView, m_eglFrameNum, recovery.window, recovery.generation);
					}
					recovery = {};
				}
			}
			if (NULL != fb && NULL == fb->m_swapChain && (0 != fault || m_eglViewClearedColor) )
			{
				setEglFramebufferContentFault(*fb, fault);
			}
			if (0 != fault)
			{
				if (NULL != m_eglLastBindings)
				{
					eglSkipWrites(*m_eglLastBindings, fault);
				}
				m_fbDiscard = BGFX_CLEAR_NONE;
				m_rtMsaa = false;
				if (m_eglViewWritesShared)
				{
					suppressEglFrameOutput(fault);
					return;
				}
				if (!isValid(m_fbh))
				{
					suppressEglMainOutput(fault);
					return;
				}
				FrameBufferGL& fb = m_frameBuffers[m_fbh.idx];
				if (NULL == fb.m_swapChain)
				{
					return; // The attachments carry the fault to actual readers.
				}
				fb.m_eglFrameFailed = true;
				fb.m_eglLastWindowFault = fault;
				fb.m_needPresent = false;
				bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=skip-window-output window=%u frame=%u window_generation=%u\n"
					, fault, m_fbh.idx, m_eglFrameNum, fb.m_eglWindowGeneration
					);
				notifyEglFault(OpenGLFaultAction::DropWindow, fault, m_fbh);
			}
		}
#endif

		uint32_t setFrameBuffer(FrameBufferHandle _fbh, uint32_t _height, uint16_t _discard = BGFX_CLEAR_NONE, bool _msaa = true)
		{
			resolveFrameBuffer(_fbh);

			if (m_fbh.idx != _fbh.idx)
			{
				discardFrameBuffer();
			}

			destroyVertexArray();
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (!bindMainEglContext("view-restore-main") )
			{
				return 0;
			}
#elif BGFX_USE_WGL
			if (!bindMainWglContext() )
			{
				return 0;
			}
#else
			m_glctx.makeCurrent(NULL);
#endif
			bool swapChain = false;

			if (!isValid(_fbh) )
			{
				m_needPresent |= true;

				m_currentFbo = m_msaaBackBufferFbo;
			}
			else
			{
				FrameBufferGL& frameBuffer = m_frameBuffers[_fbh.idx];
				_height = frameBuffer.m_height;
				if (UINT16_MAX != frameBuffer.m_denseIdx)
				{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
					const int32_t error = m_glctx.makeCurrentStatus(frameBuffer.m_swapChain);
					if (EGL_SUCCESS != error)
					{
						if (const uint32_t lost = retireEglContext(error, _fbh, "view-make-current"); 0 != lost)
						{
							suppressEglFrameOutput(lost);
							return 0;
						}
						BGFX_FATAL(!isEglGlStrict(), Fatal::DebugCheck, "eglMakeCurrent failed: 0x%x", error);
						const uint32_t id = ++s_eglFaultSerial;
						frameBuffer.m_eglFrameFailed = true;
						frameBuffer.m_eglLastWindowFault = id;
						frameBuffer.m_needPresent = false;
						bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u phase=window-view operation=eglMakeCurrent error=0x%x action=skip-window-output window=%u frame=%u window_generation=%u\n"
							, id, error, _fbh.idx, m_eglFrameNum, frameBuffer.m_eglWindowGeneration);
						notifyEglFault(OpenGLFaultAction::DropWindow, id, _fbh);
						// Failed EGL binds leave the main context current.
						m_fbh = BGFX_INVALID_HANDLE;
						m_fbDiscard = BGFX_CLEAR_NONE;
						m_rtMsaa = false;
						m_currentFbo = m_msaaBackBufferFbo;
						GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_currentFbo) );
						createVertexArray(false);
						return 0;
					}
#elif BGFX_USE_WGL
					if (!m_glctx.makeCurrent(frameBuffer.m_swapChain) )
					{
						frameBuffer.m_wglOutputFault = m_glctx.bindFault(frameBuffer.m_swapChain);
						frameBuffer.m_wglFaultFrame = m_wglFrame;
						frameBuffer.m_needPresent = false;
						m_fbh = BGFX_INVALID_HANDLE;
						m_fbDiscard = BGFX_CLEAR_NONE;
						m_rtMsaa = false;
						if (bindMainWglContext() )
						{
							m_currentFbo = m_msaaBackBufferFbo;
							GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_currentFbo) );
							createVertexArray(false);
						}
						notifyWglFault(OpenGLFaultAction::DropWindow, frameBuffer.m_wglOutputFault, _fbh);
						return 0;
					}
#else
					m_glctx.makeCurrent(frameBuffer.m_swapChain);
#endif
					swapChain = true;
#if !(BGFX_USE_EGL && BX_PLATFORM_LINUX)
					GL_CHECK(glFrontFace(GL_CW) );
#endif

					frameBuffer.m_needPresent = true;
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
					frameBuffer.m_needPresent = !frameBuffer.m_eglFrameFailed;
#endif
					m_currentFbo = 0;
				}
				else
				{
					m_glctx.makeCurrent(NULL);
					m_currentFbo = frameBuffer.m_fbo[0];
				}
			}

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			m_fbh = _fbh;
			beginEglView(_fbh);
			if (swapChain)
			{
				GL_CHECK(glFrontFace(GL_CW) );
			}
#endif
			createVertexArray(swapChain);

			if (m_srgbWriteControlSupport)
			{
				if (0 == m_currentFbo)
				{
					if (0 != (m_resolution.reset & BGFX_RESET_SRGB_BACKBUFFER) )
					{
						GL_CHECK(glEnable(GL_FRAMEBUFFER_SRGB) );
					}
					else
					{
						GL_CHECK(glDisable(GL_FRAMEBUFFER_SRGB) );
					}
				}
				else
				{
					// actual sRGB write/blending determined by FBO's color attachments format
					GL_CHECK(glEnable(GL_FRAMEBUFFER_SRGB) );
				}
			}

			GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_currentFbo) );

			m_fbh       = _fbh;
			m_fbDiscard = _discard;
			m_rtMsaa    = _msaa;

			return _height;
		}

		uint32_t getNumRt() const
		{
			if (isValid(m_fbh) )
			{
				const FrameBufferGL& frameBuffer = m_frameBuffers[m_fbh.idx];
				return frameBuffer.m_num;
			}

			return 1;
		}

		void createMsaaFbo(uint32_t _width, uint32_t _height, uint32_t _msaa)
		{
			if (0 == m_msaaBackBufferFbo // iOS
			&&  1 < _msaa
			&& !m_glctx.m_msaaContext)
			{
				GLenum storageFormat = m_resolution.reset & BGFX_RESET_SRGB_BACKBUFFER
					? GL_SRGB8_ALPHA8
					: GL_RGBA8
					;

				GLenum attachment = BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) || m_gles3
					? GL_DEPTH_STENCIL_ATTACHMENT
					: GL_DEPTH_ATTACHMENT
					;

				GL_CHECK(glGenFramebuffers(1, &m_msaaBackBufferFbo) );
				GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_msaaBackBufferFbo) );

				if (m_gles3)
				{
					GL_CHECK(glGenTextures(BX_COUNTOF(m_msaaBackBufferTextures), m_msaaBackBufferTextures) );
					GL_CHECK(glBindTexture(GL_TEXTURE_2D, m_msaaBackBufferTextures[0]) );
					GL_CHECK(glTexStorage2D(GL_TEXTURE_2D, 1, storageFormat, _width, _height) );
					GL_CHECK(glFramebufferTexture2DMultisampleEXT(
						  GL_FRAMEBUFFER
						, GL_COLOR_ATTACHMENT0
						, GL_TEXTURE_2D
						, m_msaaBackBufferTextures[0]
						, 0
						, _msaa
						) );
					GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_msaaBackBufferFbo) );

					GL_CHECK(glBindTexture(GL_TEXTURE_2D, m_msaaBackBufferTextures[1]) );
					GL_CHECK(glTexStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH24_STENCIL8, _width, _height) );
					GL_CHECK(glFramebufferTexture2DMultisampleEXT(
						  GL_FRAMEBUFFER
						, attachment
						, GL_TEXTURE_2D
						, m_msaaBackBufferTextures[1]
						, 0
						, _msaa
						) );
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
					frameBufferValidate();
					if (!allowEglGlCall() )
					{
						return;
					}
					GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, 0) );
#else
					GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, 0) );
					BX_ASSERT(GL_FRAMEBUFFER_COMPLETE == glCheckFramebufferStatus(GL_FRAMEBUFFER)
						, "glCheckFramebufferStatus failed 0x%08x"
						, glCheckFramebufferStatus(GL_FRAMEBUFFER)
						);
#endif

					if (0 == m_msaaBlitProgram)
					{
						static const char* msaa_blit_vs =
							R"(#version 300 es
							precision highp float;
							out vec2 UV;
							void main()
							{
								float x = -1.0 + float( (gl_VertexID & 1) << 2);
								float y = -1.0 + float( (gl_VertexID & 2) << 1);
								gl_Position = vec4(x, y, 0, 1);
								UV = vec2(gl_Position.x + 1.0, gl_Position.y + 1.0) * 0.5;
							}
						)";

						static const char* msaa_blit_fs =
							R"(#version 300 es
							precision mediump float;
							in vec2 UV;
							uniform sampler2D msaaTexture;
							out vec4 oFragColor;
							void main()
							{
								oFragColor = texture(msaaTexture, UV);
							}
						)";

						const GLchar* vs = msaa_blit_vs;
						const GLchar* fs = msaa_blit_fs;

						GLuint shader_vs = glCreateShader(GL_VERTEX_SHADER);
						{
							BX_WARN(0 != shader_vs, "Failed to create msaa Blit Vertex shader.");
							GL_CHECK(glShaderSource(shader_vs, 1, &vs, NULL) );
							GL_CHECK(glCompileShader(shader_vs) );

							GLint compiled = 0;
							GL_CHECK(glGetShaderiv(shader_vs, GL_COMPILE_STATUS, &compiled) );
							BX_WARN(0 == shader_vs, "Unable to compile msaa Blit Vertex shader.");
						}

						GLuint shader_fs = glCreateShader(GL_FRAGMENT_SHADER);
						{
							BX_WARN(0 != shader_fs, "Failed to create msaa Blit Fragment shader.");
							GL_CHECK(glShaderSource(shader_fs, 1, &fs, NULL) );
							GL_CHECK(glCompileShader(shader_fs) );

							GLint compiled = 0;
							GL_CHECK(glGetShaderiv(shader_fs, GL_COMPILE_STATUS, &compiled) );
							BX_WARN(0 == shader_vs, "Unable to compile msaa Blit Fragment shader.");
						}

						m_msaaBlitProgram = glCreateProgram();

						if (m_msaaBlitProgram)
						{
							GL_CHECK(glAttachShader(m_msaaBlitProgram, shader_vs) );
							GL_CHECK(glAttachShader(m_msaaBlitProgram, shader_fs) );
							GL_CHECK(glLinkProgram(m_msaaBlitProgram) );

							GLint linked = 0;
							GL_CHECK(glGetProgramiv(m_msaaBlitProgram, GL_LINK_STATUS, &linked) );

							if (0 == linked)
							{
								char log[1024];
								GL_CHECK(glGetProgramInfoLog(
									  m_msaaBlitProgram
									, sizeof(log)
									, NULL
									, log
									) );
								BX_TRACE("%d: %s", linked, log);
							}

							GL_CHECK(glDetachShader(m_msaaBlitProgram, shader_vs) );
							GL_CHECK(glDeleteShader(shader_vs) );

							GL_CHECK(glDetachShader(m_msaaBlitProgram, shader_fs) );
							GL_CHECK(glDeleteShader(shader_fs) );
						}
					}
				}
				else
				{
					GL_CHECK(glGenRenderbuffers(BX_COUNTOF(m_msaaBackBufferRbos), m_msaaBackBufferRbos) );

					GL_CHECK(glBindRenderbuffer(GL_RENDERBUFFER, m_msaaBackBufferRbos[0]) );
					GL_CHECK(glRenderbufferStorageMultisample(
						  GL_RENDERBUFFER
						, _msaa
						, storageFormat
						, _width
						, _height
						) );

					GL_CHECK(glBindRenderbuffer(GL_RENDERBUFFER, m_msaaBackBufferRbos[1]) );
					GL_CHECK(glRenderbufferStorageMultisample(
						  GL_RENDERBUFFER
						, _msaa
						, GL_DEPTH24_STENCIL8
						, _width
						, _height
						) );

					GL_CHECK(glFramebufferRenderbuffer(
						  GL_FRAMEBUFFER
						, GL_COLOR_ATTACHMENT0
						, GL_RENDERBUFFER
						, m_msaaBackBufferRbos[0]
						) );
					GL_CHECK(glFramebufferRenderbuffer(
						  GL_FRAMEBUFFER
						, attachment
						, GL_RENDERBUFFER
						, m_msaaBackBufferRbos[1]
						) );

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
					frameBufferValidate();
#else
					BX_ASSERT(GL_FRAMEBUFFER_COMPLETE == glCheckFramebufferStatus(GL_FRAMEBUFFER)
						, "glCheckFramebufferStatus failed 0x%08x"
						, glCheckFramebufferStatus(GL_FRAMEBUFFER)
						);
#endif
				}
			}
		}

		void destroyMsaaFbo()
		{
			if (m_backBufferFbo != m_msaaBackBufferFbo // iOS
			&&  0 != m_msaaBackBufferFbo)
			{
				GL_CHECK(glDeleteFramebuffers(1, &m_msaaBackBufferFbo) );
				m_msaaBackBufferFbo = 0;

				if (m_gles3)
				{
					if (0 != m_msaaBackBufferTextures[0])
					{
						GL_CHECK(glDeleteTextures(BX_COUNTOF(m_msaaBackBufferTextures), m_msaaBackBufferTextures) );
						m_msaaBackBufferTextures[0] = 0;
						m_msaaBackBufferTextures[1] = 0;
					}
					if (0 != m_msaaBlitProgram)
					{
						GL_CHECK(glDeleteProgram(m_msaaBlitProgram) );
						m_msaaBlitProgram = 0;
					}
				}
				else
				{
					if (0 != m_msaaBackBufferRbos[0])
					{
						GL_CHECK(glDeleteRenderbuffers(BX_COUNTOF(m_msaaBackBufferRbos), m_msaaBackBufferRbos) );
						m_msaaBackBufferRbos[0] = 0;
						m_msaaBackBufferRbos[1] = 0;
					}
				}
			}
		}

		void blitMsaaFbo()
		{
			if (m_backBufferFbo != m_msaaBackBufferFbo // iOS
			&&  0 != m_msaaBackBufferFbo)
			{
				GL_CHECK(glDisable(GL_SCISSOR_TEST) );
				GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_backBufferFbo) );
				GL_CHECK(glBindFramebuffer(GL_READ_FRAMEBUFFER, m_msaaBackBufferFbo) );
				GL_CHECK(glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0) );

				const uint32_t width  = m_resolution.width;
				const uint32_t height = m_resolution.height;
				const GLenum filter = BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) || !m_gles3
					? GL_NEAREST
					: GL_LINEAR
					;

				if (m_gles3)
				{
					GL_CHECK(glUseProgram(m_msaaBlitProgram) );
					GL_CHECK(glActiveTexture(GL_TEXTURE0) );
					GL_CHECK(glBindTexture(GL_TEXTURE_2D, m_msaaBackBufferTextures[0]) );
					GL_CHECK(glDrawArrays(GL_TRIANGLES, 0, 3) );
				}
				else
				{
					GL_CHECK(glBlitFramebuffer(
						  0
						, 0
						, width
						, height
						, 0
						, 0
						, width
						, height
						, GL_COLOR_BUFFER_BIT
						, filter
						) );
				}

				GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_backBufferFbo) );
			}
		}

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		void refreshEglMainMsaa(const Resolution& _resolution)
		{
			const uint32_t quality = (_resolution.reset & BGFX_RESET_MSAA_MASK) >> BGFX_RESET_MSAA_SHIFT;
			const uint32_t samples = bx::min(m_maxMsaa, 0 == quality ? 0 : 1 << quality);
			const uint32_t previous = m_eglMsaaSetupFault;
			if (samples <= 1 || m_glctx.m_msaaContext)
			{
				m_eglMsaaSetupFault = 0;
				return;
			}

			EglGlFaultScope setup;
			setup.begin(m_glctx, "main-msaa-resize", m_eglFrameNum, UINT16_MAX,
				UINT16_MAX, NULL, m_backBufferFbo, m_vao);
			if (allowEglGlCall() )
			{
				createMsaaFbo(_resolution.width, _resolution.height, samples);
			}
			if (0 != setup.m_fault && !m_glctx.m_contextLost)
			{
				releaseEglFailedSetupObject("glDeleteFramebuffers", glDeleteFramebuffers, m_msaaBackBufferFbo);
				m_msaaBackBufferFbo = m_backBufferFbo;
				for (GLuint& object : m_msaaBackBufferRbos)
				{
					if (m_gles3)
					{
						releaseEglFailedSetupObject("glDeleteTextures", glDeleteTextures, object);
					}
					else
					{
						releaseEglFailedSetupObject("glDeleteRenderbuffers", glDeleteRenderbuffers, object);
					}
					object = 0;
				}
				discardEglShaderObject("glDeleteProgram", glDeleteProgram, m_msaaBlitProgram);
				m_msaaBlitProgram = 0;
			}
			m_eglMsaaSetupFault = setup.finish();
			if (m_glctx.m_contextLost)
			{
				return;
			}

			EglGlFaultScope restore;
			restore.begin(m_glctx, "main-msaa-restore", m_eglFrameNum, UINT16_MAX,
				UINT16_MAX, NULL, m_backBufferFbo, m_vao);
			GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_backBufferFbo) );
			if (const uint32_t fault = restore.finish(); 0 != fault)
			{
				suppressEglFrameOutput(fault);
				return;
			}
			m_currentFbo = m_backBufferFbo;
			if (0 != m_eglMsaaSetupFault && m_eglMsaaSetupFault != previous)
			{
				bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=use-single-sample-main frame=%u width=%u height=%u\n"
					, m_eglMsaaSetupFault, m_eglFrameNum, _resolution.width, _resolution.height);
			}
			else if (0 == m_eglMsaaSetupFault && 0 != previous)
			{
				bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=resume-main-msaa frame=%u samples=%u\n"
					, previous, m_eglFrameNum, samples);
			}
		}
#endif

		void setRenderContextSize(const Resolution& _resolution)
		{
			if (!m_glctx.isValid() )
			{
				m_glctx.create(_resolution);
			}
			else
			{
				destroyMsaaFbo();

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				if (const int32_t error = m_glctx.resize(_resolution); EGL_SUCCESS != error)
				{
					suppressEglFrameOutput(retireEglContext(error, BGFX_INVALID_HANDLE, "resize-swap-interval") );
					return;
				}
				refreshEglMainMsaa(_resolution);
#else
				m_glctx.resize(_resolution);

				uint32_t msaa = (_resolution.reset & BGFX_RESET_MSAA_MASK)>>BGFX_RESET_MSAA_SHIFT;
				msaa = bx::min(m_maxMsaa, msaa == 0 ? 0 : 1<<msaa);

				createMsaaFbo(_resolution.width, _resolution.height, msaa);
#endif
			}

			m_flip = true;
		}

		void invalidateCache()
		{
			if (m_samplerObjectSupport)
			{
				m_samplerStateCache.invalidate();
			}

			m_textureViewStateCache.invalidate();
		}

		void setSamplerState(uint32_t _stage, uint32_t _numMips, uint32_t _flags, const float _rgba[4])
		{
			BX_ASSERT(m_samplerObjectSupport, "Cannot use Sampler Objects");

			if (0 == (BGFX_SAMPLER_INTERNAL_DEFAULT & _flags) )
			{
				const uint32_t index = (_flags & BGFX_SAMPLER_BORDER_COLOR_MASK) >> BGFX_SAMPLER_BORDER_COLOR_SHIFT;

				_flags &= ~BGFX_SAMPLER_RESERVED_MASK;
				_flags &= BGFX_SAMPLER_BITS_MASK;
				_flags |= _numMips<<BGFX_SAMPLER_RESERVED_SHIFT;

				GLuint sampler;

				bool hasBorderColor = false;
				bx::HashMurmur2A murmur;
				uint32_t hash;

				murmur.begin();
				murmur.add(_flags);
				if (!needBorderColor(_flags) )
				{
					murmur.add(-1);
					hash = murmur.end();

					sampler = m_samplerStateCache.find(hash).idx;
				}
				else
				{
					murmur.add(index);
					hash = murmur.end();

					if (NULL != _rgba)
					{
						hasBorderColor = true;
						sampler = 0;
					}
					else
					{
						sampler = m_samplerStateCache.find(hash).idx;
					}
				}

				if (0 == sampler)
				{
					GL_CHECK(glGenSamplers(1, &sampler) );

					GL_CHECK(glSamplerParameteri(sampler
						, GL_TEXTURE_WRAP_S
						, s_textureAddress[(_flags&BGFX_SAMPLER_U_MASK)>>BGFX_SAMPLER_U_SHIFT]
						) );
					GL_CHECK(glSamplerParameteri(sampler
						, GL_TEXTURE_WRAP_T
						, s_textureAddress[(_flags&BGFX_SAMPLER_V_MASK)>>BGFX_SAMPLER_V_SHIFT]
						) );
					GL_CHECK(glSamplerParameteri(sampler
						, GL_TEXTURE_WRAP_R
						, s_textureAddress[(_flags&BGFX_SAMPLER_W_MASK)>>BGFX_SAMPLER_W_SHIFT]
						) );

					GLenum minFilter;
					GLenum magFilter;
					getFilters(_flags, 1 < _numMips, magFilter, minFilter);
					GL_CHECK(glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, magFilter) );
					GL_CHECK(glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, minFilter) );

					if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) )
					{
						GL_CHECK(glSamplerParameterf(sampler, GL_TEXTURE_LOD_BIAS, float(BGFX_CONFIG_MIP_LOD_BIAS) ) );
					}

					if (m_borderColorSupport
					&&  hasBorderColor)
					{
						GL_CHECK(glSamplerParameterfv(sampler, GL_TEXTURE_BORDER_COLOR, _rgba) );
					}

					if (0 != (_flags & (BGFX_SAMPLER_MIN_ANISOTROPIC|BGFX_SAMPLER_MAG_ANISOTROPIC) )
					&&  0.0f < m_maxAnisotropy)
					{
						GL_CHECK(glSamplerParameterf(sampler, GL_TEXTURE_MAX_ANISOTROPY_EXT, m_maxAnisotropy) );
					}

					if (m_gles3
					||  m_shadowSamplersSupport)
					{
						const uint32_t cmpFunc = (_flags&BGFX_SAMPLER_COMPARE_MASK)>>BGFX_SAMPLER_COMPARE_SHIFT;
						if (0 == cmpFunc)
						{
							GL_CHECK(glSamplerParameteri(sampler, GL_TEXTURE_COMPARE_MODE, GL_NONE) );
						}
						else
						{
							GL_CHECK(glSamplerParameteri(sampler, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE) );
							GL_CHECK(glSamplerParameteri(sampler, GL_TEXTURE_COMPARE_FUNC, s_cmpFunc[cmpFunc]) );
						}
					}

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
					if (!allowEglGlCall())
					{
						releaseEglFailedSetupObject("glDeleteSamplers", glDeleteSamplers, sampler);
						return;
					}
#endif
					m_samplerStateCache.add(hash, SamplerGL{sampler});
				}

				GL_CHECK(glBindSampler(_stage, sampler) );
			}
			else
			{
				GL_CHECK(glBindSampler(_stage, 0) );
			}
		}

		bool isVisible(Frame* _render, OcclusionQueryHandle _handle, bool _visible)
		{
			m_occlusionQuery.resolve(_render);
			return m_occlusionQuery.m_unavailable[_handle.idx]
				|| (BX_ENABLED(BGFX_USE_EGL && BX_PLATFORM_LINUX)
					&& (!m_occlusionQuerySupport || INT32_MIN == _render->m_occlusion[_handle.idx]) )
				|| _visible == (0 != _render->m_occlusion[_handle.idx]);
		}

		void updateCapture()
		{
			if (m_resolution.reset&BGFX_RESET_CAPTURE)
			{
				m_captureSize = m_resolution.width*m_resolution.height*4;
				m_capture = bx::realloc(g_allocator, m_capture, m_captureSize);
				g_callback->captureBegin(m_resolution.width, m_resolution.height, m_resolution.width*4, TextureFormat::BGRA8, true);
			}
			else
			{
				captureFinish();
			}
		}

		void capture()
		{
			if (NULL != m_capture)
			{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				EglGlFaultScope scope;
				scope.begin(m_glctx, "capture-frame", m_eglFrameNum, UINT16_MAX, UINT16_MAX, NULL, m_backBufferFbo, m_vao);
#endif
				GL_CHECK(glReadPixels(0
					, 0
					, m_resolution.width
					, m_resolution.height
					, m_readPixelsFmt
					, GL_UNSIGNED_BYTE
					, m_capture
					) );

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				if (const uint32_t id = scope.finish(); 0 != id)
				{
					bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=discard-capture frame=%u\n", id, m_eglFrameNum);
					return;
				}
#endif
				if (GL_RGBA == m_readPixelsFmt)
				{
					bimg::imageSwizzleBgra8(
						  m_capture
						, m_resolution.width*4
						, m_resolution.width
						, m_resolution.height
						, m_capture
						, m_resolution.width*4
						);
				}

				g_callback->captureFrame(m_capture, m_captureSize);
			}
		}

		void captureFinish()
		{
			if (NULL != m_capture)
			{
				g_callback->captureEnd();
				bx::free(g_allocator, m_capture);
				m_capture = NULL;
				m_captureSize = 0;
			}
		}

		bool programFetchFromCache(GLuint programId, uint64_t _id)
		{
			_id ^= m_hash;

			bool cached = false;

			if (m_programBinarySupport)
			{
				uint32_t length = g_callback->cacheReadSize(_id);
				if (length > sizeof(GLenum))
				{
					void* data = bx::alloc(g_allocator, length);
					if (g_callback->cacheRead(_id, data, length) )
					{
						bx::Error err;
						bx::MemoryReader reader(data, length);

						GLenum format;
						bx::read(&reader, format, &err);

						GL_CHECK(glProgramBinary(programId, format, reader.getDataPtr(), (GLsizei)reader.remaining() ) );
						GLint linked = GL_FALSE;
						GL_CHECK(glGetProgramiv(programId, GL_LINK_STATUS, &linked) );
						cached = GL_TRUE == linked;
					}

					bx::free(g_allocator, data);
				}

#if BGFX_CONFIG_RENDERER_OPENGL
				GL_CHECK(glProgramParameteri(programId, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE) );
#endif // BGFX_CONFIG_RENDERER_OPENGL
			}

			return cached;
		}

		void programCache(GLuint programId, uint64_t _id)
		{
			_id ^= m_hash;

			if (m_programBinarySupport)
			{
				GLint programLength = 0;
				GL_CHECK(glGetProgramiv(programId, GL_PROGRAM_BINARY_LENGTH, &programLength) );

				if (0 < programLength)
				{
					uint32_t length = programLength + 4;
					uint8_t* data = (uint8_t*)bx::alloc(g_allocator, length);
					GLenum format = 0;
					GLsizei written = 0;
					GL_CHECK(glGetProgramBinary(programId, programLength, &written, &format, &data[4]) );
					if (0 < written
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
					&&  allowEglGlCall()
#endif
					)
					{
						*(uint32_t*)data = format;
						g_callback->cacheWrite(_id, data, written + 4);
					}

					bx::free(g_allocator, data);
				}
			}
		}

		void commit(UniformBuffer& _uniformBuffer)
		{
			_uniformBuffer.reset();

			for (;;)
			{
				uint32_t opcode = _uniformBuffer.read();

				if (UniformType::End == opcode)
				{
					break;
				}

				uint8_t type;
				uint16_t ignore;
				uint16_t num;
				uint16_t copy;
				UniformBuffer::decodeOpcode(opcode, type, ignore, num, copy);

				const char* data;
				if (copy)
				{
					data = _uniformBuffer.read(g_uniformTypeSize[type]*num);
				}
				else
				{
					UniformHandle handle;
					bx::memCopy(&handle, _uniformBuffer.read(sizeof(UniformHandle) ), sizeof(UniformHandle) );
					data = (const char*)m_uniforms[handle.idx];
				}

				uint32_t loc = _uniformBuffer.read();

				switch (type)
				{
#if BX_PLATFORM_EMSCRIPTEN
				// For WebAssembly the array forms glUniform1iv/glUniform4fv are much slower compared to glUniform1i/glUniform4f
				// since they need to marshal an array over from Wasm to JS, so optimize the case when there is exactly one
				// uniform to upload.
				case UniformType::Sampler:
					if (num > 1)
					{
						setUniform1iv(loc, num, (int32_t*)data);
					}
					else
					{
						setUniform1i(loc, *(int32_t*)data);
					}
					break;

				case UniformType::Vec4:
					if (num > 1)
					{
						setUniform4fv(loc, num, (float*)data);
					}
					else
					{
						float* vec4 = (float*)data;
						setUniform4f(loc, vec4[0], vec4[1], vec4[2], vec4[3]);
					}
					break;
#else
				case UniformType::Sampler:
					setUniform1iv(loc, num, (int32_t*)data);
					break;

				case UniformType::Vec4:
					setUniform4fv(loc, num, (float*)data);
					break;
#endif // BX_PLATFORM_EMSCRIPTEN

				case UniformType::Mat3:
					setUniformMatrix3fv(loc, num, GL_FALSE, (float*)data);
					break;

				case UniformType::Mat4:
					setUniformMatrix4fv(loc, num, GL_FALSE, (float*)data);
					break;

				case UniformType::End:
					break;

				default:
					BX_TRACE("%4d: INVALID 0x%08x, t %d, l %d, n %d, c %d", _uniformBuffer.getPos(), opcode, type, loc, num, copy);
					break;
				}
			}
		}

		void clearQuad(const ClearQuad& _clearQuad, const Rect& _rect, const Clear& _clear, uint32_t _height, const float _palette[][4])
		{
			uint32_t numMrt = 1;
			FrameBufferHandle fbh = m_fbh;
			if (isValid(fbh) )
			{
				const FrameBufferGL& fb = m_frameBuffers[fbh.idx];
				numMrt = bx::max(1, fb.m_num);
			}

			const bool flipRectY = !(BX_ENABLED(BGFX_CONFIG_GL_NORMALIZE_NDC_CONVENTIONS)
				&& isValid(fbh)
				&& NULL == m_frameBuffers[fbh.idx].m_swapChain
				);
			const uint32_t rectY = flipRectY
				? _height-_rect.m_height-_rect.m_y
				: _rect.m_y
				;

			if (1 == numMrt)
			{
				GLuint flags = 0;
				if (BGFX_CLEAR_COLOR & _clear.m_flags)
				{
					if (BGFX_CLEAR_COLOR_USE_PALETTE & _clear.m_flags)
					{
						uint8_t index = (uint8_t)bx::min(BGFX_CONFIG_MAX_COLOR_PALETTE-1, _clear.m_index[0]);
						const float* rgba = _palette[index];
						const float rr = rgba[0];
						const float gg = rgba[1];
						const float bb = rgba[2];
						const float aa = rgba[3];
						GL_CHECK(glClearColor(rr, gg, bb, aa) );
					}
					else
					{
						float rr = _clear.m_index[0]*1.0f/255.0f;
						float gg = _clear.m_index[1]*1.0f/255.0f;
						float bb = _clear.m_index[2]*1.0f/255.0f;
						float aa = _clear.m_index[3]*1.0f/255.0f;
						GL_CHECK(glClearColor(rr, gg, bb, aa) );
					}

					flags |= GL_COLOR_BUFFER_BIT;
					GL_CHECK(glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE) );
				}

				if (BGFX_CLEAR_DEPTH & _clear.m_flags)
				{
					flags |= GL_DEPTH_BUFFER_BIT;
					GL_CHECK(glClearDepth(_clear.m_depth) );
					GL_CHECK(glDepthMask(GL_TRUE) );
				}

				if (BGFX_CLEAR_STENCIL & _clear.m_flags)
				{
					flags |= GL_STENCIL_BUFFER_BIT;
					GL_CHECK(glClearStencil(_clear.m_stencil) );
					GL_CHECK(glStencilMask(0xff) );
				}

				if (0 != flags)
				{
					GL_CHECK(glEnable(GL_SCISSOR_TEST) );
					GL_CHECK(glScissor(_rect.m_x, rectY, _rect.m_width, _rect.m_height) );
					GL_CHECK(glClear(flags) );
					GL_CHECK(glDisable(GL_SCISSOR_TEST) );
				}
			}
			else
			{
				ProgramGL& program = m_program[_clearQuad.m_program[numMrt-1].idx];
				if (0 == program.m_id)
				{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
					m_eglViewFault.m_fault = program.m_creationFault;
#endif
					return;
				}
				if (0 != m_vao)
				{
					GL_CHECK(glBindVertexArray(m_vao) );
				}

				GL_CHECK(glDisable(GL_SCISSOR_TEST) );
				GL_CHECK(glDisable(GL_CULL_FACE) );
				GL_CHECK(glDisable(GL_BLEND) );

				GLboolean colorMask = !!(BGFX_CLEAR_COLOR & _clear.m_flags);
				GL_CHECK(glColorMask(colorMask, colorMask, colorMask, colorMask) );

				if (BGFX_CLEAR_DEPTH & _clear.m_flags)
				{
					GL_CHECK(glEnable(GL_DEPTH_TEST) );
					GL_CHECK(glDepthFunc(GL_ALWAYS) );
					GL_CHECK(glDepthMask(GL_TRUE) );
				}
				else
				{
					GL_CHECK(glDisable(GL_DEPTH_TEST) );
				}

				if (BGFX_CLEAR_STENCIL & _clear.m_flags)
				{
					GL_CHECK(glEnable(GL_STENCIL_TEST) );
					GL_CHECK(glStencilMask(0xff) );
					GL_CHECK(glStencilFuncSeparate(GL_FRONT_AND_BACK, GL_ALWAYS, _clear.m_stencil,  0xff) );
					GL_CHECK(glStencilOpSeparate(GL_FRONT_AND_BACK, GL_REPLACE, GL_REPLACE, GL_REPLACE) );
				}
				else
				{
					GL_CHECK(glDisable(GL_STENCIL_TEST) );
				}

				const VertexBufferGL&   vb = m_vertexBuffers[_clearQuad.m_vb.idx];
				const VertexLayout& layout = m_vertexLayouts[_clearQuad.m_layout.idx];

				GL_CHECK(glBindBuffer(GL_ARRAY_BUFFER, vb.m_id) );

				setProgram(program.m_id);
				program.bindAttributesBegin();
				program.bindAttributes(layout, 0);
				program.bindAttributesEnd();

				if (!isValid(m_clearQuadColor) )
				{
					const UniformRegInfo* infoClearColor = m_uniformReg.find("bgfx_clear_color");
					if (NULL != infoClearColor)
					{
						m_clearQuadColor = infoClearColor->m_handle;
					}
				}

				if (!isValid(m_clearQuadDepth) )
				{
					const UniformRegInfo* infoClearDepth = m_uniformReg.find("bgfx_clear_depth");
					if (NULL != infoClearDepth)
					{
						m_clearQuadDepth = infoClearDepth->m_handle;
					}
				}

				const float indirectArgBase[4] = { 0.0f, 0.0f, 0.0f, (float)_height };

				for (uint32_t ii = 0; ii < program.m_numPredefined; ++ii)
				{
					const PredefinedUniform& predefined = program.m_predefined[ii];

					if (PredefinedUniform::IndirectArgBase == predefined.m_type)
					{
						setUniform4fv(predefined.m_loc, 1, indirectArgBase);
						break;
					}
				}

				float mrtClearDepth[4] = { g_caps.homogeneousDepth ? (_clear.m_depth * 2.0f - 1.0f) : _clear.m_depth };
				updateUniform(m_clearQuadDepth.idx, mrtClearDepth, sizeof(float)*4);

				float mrtClearColor[BGFX_CONFIG_MAX_FRAME_BUFFER_ATTACHMENTS][4];

				if (BGFX_CLEAR_COLOR_USE_PALETTE & _clear.m_flags)
				{
					for (uint32_t ii = 0; ii < numMrt; ++ii)
					{
						uint8_t index = (uint8_t)bx::min(BGFX_CONFIG_MAX_COLOR_PALETTE-1, _clear.m_index[ii]);
						bx::memCopy(mrtClearColor[ii], _palette[index], 16);
					}
				}
				else
				{
					float rgba[4] =
					{
						_clear.m_index[0] * 1.0f / 255.0f,
						_clear.m_index[1] * 1.0f / 255.0f,
						_clear.m_index[2] * 1.0f / 255.0f,
						_clear.m_index[3] * 1.0f / 255.0f,
					};

					for (uint32_t ii = 0; ii < numMrt; ++ii)
					{
						bx::memCopy(mrtClearColor[ii], rgba, 16);
					}
				}

				updateUniform(m_clearQuadColor.idx, mrtClearColor[0], numMrt * sizeof(float) * 4);

				commit(*program.m_constantBuffer);

				GL_CHECK(glDrawArrays(GL_TRIANGLE_STRIP
					, 0
					, 4
					) );
			}
		}

		void setProgram(GLuint program)
		{
			m_uniformStateCache.saveCurrentProgram(program);
			GL_CHECK(glUseProgram(program) );
		}

		// Cache uniform uploads to avoid redundant uploading of state that is
		// already set to a shader program
		void setUniform1i(uint32_t loc, int value)
		{
			if (m_uniformStateCache.updateUniformCache(loc, value) )
			{
				GL_CHECK(glUniform1i(loc, value) );
			}
		}

		void setUniform1iv(uint32_t loc, int num, const int *data)
		{
			bool changed = false;
			for(int i = 0; i < num; ++i)
			{
				if (m_uniformStateCache.updateUniformCache(loc+i, data[i]) )
				{
					changed = true;
				}
			}
			if (changed)
			{
				GL_CHECK(glUniform1iv(loc, num, data) );
			}
		}

		void setUniform4f(uint32_t loc, float x, float y, float z, float w)
		{
			UniformStateCache::f4 f; f.val[0] = x; f.val[1] = y; f.val[2] = z; f.val[3] = w;
			if (m_uniformStateCache.updateUniformCache(loc, f) )
			{
				GL_CHECK(glUniform4f(loc, x, y, z, w) );
			}
		}

		void setUniform4fv(uint32_t loc, int num, const float *data)
		{
			bool changed = false;
			for(int i = 0; i < num; ++i)
			{
				if (m_uniformStateCache.updateUniformCache(loc+i, *(const UniformStateCache::f4*)&data[4*i]) )
				{
					changed = true;
				}
			}
			if (changed)
			{
				GL_CHECK(glUniform4fv(loc, num, data) );
			}
		}

		void setUniformMatrix3fv(uint32_t loc, int num, GLboolean transpose, const float *data)
		{
			bool changed = false;
			for(int i = 0; i < num; ++i)
			{
				if (m_uniformStateCache.updateUniformCache(loc+i, *(const UniformStateCache::f3x3*)&data[9*i]) )
				{
					changed = true;
				}
			}
			if (changed)
			{
				GL_CHECK(glUniformMatrix3fv(loc, num, transpose, data) );
			}
		}

		void setUniformMatrix4fv(uint32_t loc, int num, GLboolean transpose, const float *data)
		{
			bool changed = false;
			for(int i = 0; i < num; ++i)
			{
				if (m_uniformStateCache.updateUniformCache(loc+i, *(const UniformStateCache::f4x4*)&data[16*i]) )
				{
					changed = true;
				}
			}
			if (changed)
			{
				GL_CHECK(glUniformMatrix4fv(loc, num, transpose, data) );
			}
		}

		void* m_renderdocdll;

		uint16_t m_numWindows;
		FrameBufferHandle m_windows[BGFX_CONFIG_MAX_FRAME_BUFFERS];

		IndexBufferGL m_indexBuffers[BGFX_CONFIG_MAX_INDEX_BUFFERS];
		VertexBufferGL m_vertexBuffers[BGFX_CONFIG_MAX_VERTEX_BUFFERS];
		ShaderGL m_shaders[BGFX_CONFIG_MAX_SHADERS];
		ProgramGL m_program[BGFX_CONFIG_MAX_PROGRAMS];
		TextureGL m_textures[BGFX_CONFIG_MAX_TEXTURES];
		VertexLayout m_vertexLayouts[BGFX_CONFIG_MAX_VERTEX_LAYOUTS];
		FrameBufferGL m_frameBuffers[BGFX_CONFIG_MAX_FRAME_BUFFERS];
		UniformRegistry m_uniformReg;
		void* m_uniforms[BGFX_CONFIG_MAX_UNIFORMS];

		TimerQueryGL m_gpuTimer;
		OcclusionQueryGL m_occlusionQuery;

		StateCacheT<SamplerGL> m_samplerStateCache;
		StateCacheT<TextureViewGL> m_textureViewStateCache;
		UniformStateCache m_uniformStateCache;

		TextVideoMem m_textVideoMem;
		bool m_rtMsaa;

		FrameBufferHandle m_fbh;
		uint16_t m_fbDiscard;

		Resolution m_resolution;
		void* m_capture;
		uint32_t m_captureSize;
		float m_maxAnisotropy;
		float m_maxAnisotropyDefault;
		int32_t m_maxMsaa;
		GLuint m_vao;
		uint16_t m_maxLabelLen;
		bool m_blitSupported;
		bool m_blitFboSupported;
		bool m_textureViewSupported;
		bool m_depthStencilTexturingSupported;
		bool m_readBackSupported;
		bool m_readBackFboSupported;
		bool m_vaoSupport;
		bool m_vaoOnSwapChain = false;
		bool m_samplerObjectSupport;
		bool m_shadowSamplersSupport;
		bool m_srgbWriteControlSupport;
		bool m_borderColorSupport;
		bool m_programBinarySupport;
		bool m_textureSwizzleSupport;
		bool m_depthTextureSupport;
		bool m_timerQuerySupport;
		bool m_occlusionQuerySupport;
		bool m_atocSupport;
		bool m_conservativeRasterSupport;
		bool m_imageLoadStoreSupport;
		bool m_flip;

		uint64_t m_hash;

		GLenum m_readPixelsFmt;
		GLuint m_backBufferFbo;
		GLuint m_msaaBackBufferFbo;
		union
		{
			GLuint m_msaaBackBufferRbos[2];
			GLuint m_msaaBackBufferTextures[2];
		};
		GLuint m_msaaBlitProgram;
		GlContext m_glctx;
#if BGFX_USE_WGL
		uint32_t m_wglFrame = 0;
		uint32_t m_wglMainOutputFault = 0;
		uint16_t m_wglView = UINT16_MAX;
#endif
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		EglGlFaultScope m_eglViewFault;

		uint32_t m_eglFrameResourceFault = 0;
		uint32_t m_eglPendingAnnotationFault = 0;
		uint32_t m_eglMainOutputFault = 0;
		uint32_t m_eglReplayFault = 0;
		uint32_t m_eglInvalidTextures = 0;
		uint32_t m_eglInvalidBufferCount = 0;
		uint32_t m_eglUnavailablePrograms = 0;
		uint32_t m_eglMsaaSetupFault = 0;
		bool m_eglFramebufferRefreshPending = false;
		bool m_eglReplayBlockedTarget[BGFX_CONFIG_MAX_FRAME_BUFFERS] = {};
		uint32_t m_eglMainBindFault = 0;
		uint32_t m_eglMainBindFailedFrame = UINT32_MAX;
		uint32_t m_eglMainBindLoggedFrame = 0;
		int32_t m_eglMainBindLoggedError = EGL_SUCCESS;
		EglFaultTraceStamp m_eglFrameDropTrace;
		EglFaultTraceStamp m_eglViewDependencyTrace[BGFX_CONFIG_MAX_VIEWS];
		EglFaultTraceStamp m_eglDrawSetupTrace[BGFX_CONFIG_MAX_VIEWS];
		EglFaultTraceStamp m_eglDrawRecoveryTrace[BGFX_CONFIG_MAX_VIEWS];
		struct EglDrawRecovery { uint32_t fault; uint32_t frame; uint32_t generation; uint16_t window; };
		EglDrawRecovery m_eglDrawRecovery[BGFX_CONFIG_MAX_VIEWS] = {};
		struct EglRejectedUniform { uint32_t fault; uint32_t size; };
		EglRejectedUniform m_eglRejectedUniforms[BGFX_CONFIG_MAX_UNIFORMS] = {};
		uint16_t m_eglRejectedUniformCount = 0;
		void* m_eglVaoContext = NULL;
		uint32_t m_eglFrameNum = 0;
		uint32_t m_eglNextWindowGeneration = 0;
		uint16_t m_eglView = UINT16_MAX;
		bool m_eglViewWritesShared = false;
		bool m_eglViewClearedColor = false;
		const RenderBind* m_eglLastBindings = NULL;
		bool m_eglMainDebugCallback = false;
#endif
		bool m_needPresent;

		UniformHandle m_clearQuadColor;
		UniformHandle m_clearQuadDepth;

		const char* m_vendor;
		const char* m_renderer;
		const char* m_version;
		const char* m_glslVersion;
		bool m_gles3;

		Workaround m_workaround;

		GLuint m_currentFbo;
	};

	RendererContextGL* s_renderGL;

	RendererContextI* rendererCreate(const Init& _init)
	{
		s_renderGL = BX_NEW(g_allocator, RendererContextGL);
		if (!s_renderGL->init(_init) )
		{
			bx::deleteObject(g_allocator, s_renderGL);
			s_renderGL = NULL;
		}
		return s_renderGL;
	}

	void rendererDestroy()
	{
		s_renderGL->shutdown();
		bx::deleteObject(g_allocator, s_renderGL);
		s_renderGL = NULL;
	}

	static void frameBufferValidate()
	{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		if (!allowEglGlCall() )
		{
			return;
		}
#endif

		GLenum complete = glCheckFramebufferStatus(GL_FRAMEBUFFER);
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		if (NULL != s_eglFaultScope)
		{
			checkEglGlCall(__FILE__, uint16_t(__LINE__), "glCheckFramebufferStatus");
			if (allowEglGlCall() && GL_FRAMEBUFFER_COMPLETE != complete)
			{
				s_eglFaultScope->fail(__FILE__, uint16_t(__LINE__), "glCheckFramebufferStatus"
					, complete, "framebuffer-status", true);
			}
			return;
		}
#endif
		BX_ASSERT(GL_FRAMEBUFFER_COMPLETE == complete
			, "glCheckFramebufferStatus failed 0x%08x: %s"
			, complete
			, glEnumName(complete)
		);
		BX_UNUSED(complete);
	}

	const char* glslTypeName(GLuint _type)
	{
#define GLSL_TYPE(_ty) case _ty: return #_ty

		switch (_type)
		{
			GLSL_TYPE(GL_BOOL);
			GLSL_TYPE(GL_INT);
			GLSL_TYPE(GL_INT_VEC2);
			GLSL_TYPE(GL_INT_VEC3);
			GLSL_TYPE(GL_INT_VEC4);
			GLSL_TYPE(GL_UNSIGNED_INT);
			GLSL_TYPE(GL_UNSIGNED_INT_VEC2);
			GLSL_TYPE(GL_UNSIGNED_INT_VEC3);
			GLSL_TYPE(GL_UNSIGNED_INT_VEC4);
			GLSL_TYPE(GL_FLOAT);
			GLSL_TYPE(GL_FLOAT_VEC2);
			GLSL_TYPE(GL_FLOAT_VEC3);
			GLSL_TYPE(GL_FLOAT_VEC4);
			GLSL_TYPE(GL_FLOAT_MAT2);
			GLSL_TYPE(GL_FLOAT_MAT3);
			GLSL_TYPE(GL_FLOAT_MAT4);

			GLSL_TYPE(GL_SAMPLER_2D);
			GLSL_TYPE(GL_SAMPLER_2D_ARRAY);
			GLSL_TYPE(GL_SAMPLER_2D_MULTISAMPLE);

			GLSL_TYPE(GL_INT_SAMPLER_2D);
			GLSL_TYPE(GL_INT_SAMPLER_2D_ARRAY);
			GLSL_TYPE(GL_INT_SAMPLER_2D_MULTISAMPLE);

			GLSL_TYPE(GL_UNSIGNED_INT_SAMPLER_2D);
			GLSL_TYPE(GL_UNSIGNED_INT_SAMPLER_2D_ARRAY);
			GLSL_TYPE(GL_UNSIGNED_INT_SAMPLER_2D_MULTISAMPLE);

			GLSL_TYPE(GL_SAMPLER_2D_SHADOW);
			GLSL_TYPE(GL_SAMPLER_2D_ARRAY_SHADOW);

			GLSL_TYPE(GL_SAMPLER_3D);
			GLSL_TYPE(GL_INT_SAMPLER_3D);
			GLSL_TYPE(GL_UNSIGNED_INT_SAMPLER_3D);

			GLSL_TYPE(GL_SAMPLER_CUBE);
			GLSL_TYPE(GL_INT_SAMPLER_CUBE);
			GLSL_TYPE(GL_UNSIGNED_INT_SAMPLER_CUBE);

			GLSL_TYPE(GL_SAMPLER_CUBE_SHADOW);
			GLSL_TYPE(GL_SAMPLER_CUBE_MAP_ARRAY_SHADOW);

			GLSL_TYPE(GL_SAMPLER_CUBE_MAP_ARRAY);
			GLSL_TYPE(GL_INT_SAMPLER_CUBE_MAP_ARRAY);
			GLSL_TYPE(GL_UNSIGNED_INT_SAMPLER_CUBE_MAP_ARRAY);

			GLSL_TYPE(GL_IMAGE_1D);
			GLSL_TYPE(GL_INT_IMAGE_1D);
			GLSL_TYPE(GL_UNSIGNED_INT_IMAGE_1D);

			GLSL_TYPE(GL_IMAGE_2D);
			GLSL_TYPE(GL_IMAGE_2D_ARRAY);
			GLSL_TYPE(GL_INT_IMAGE_2D);
			GLSL_TYPE(GL_UNSIGNED_INT_IMAGE_2D);

			GLSL_TYPE(GL_IMAGE_3D);
			GLSL_TYPE(GL_INT_IMAGE_3D);
			GLSL_TYPE(GL_UNSIGNED_INT_IMAGE_3D);

			GLSL_TYPE(GL_IMAGE_CUBE);
			GLSL_TYPE(GL_INT_IMAGE_CUBE);
			GLSL_TYPE(GL_UNSIGNED_INT_IMAGE_CUBE);

			GLSL_TYPE(GL_IMAGE_CUBE_MAP_ARRAY);
			GLSL_TYPE(GL_INT_IMAGE_CUBE_MAP_ARRAY);
			GLSL_TYPE(GL_UNSIGNED_INT_IMAGE_CUBE_MAP_ARRAY);
		}

#undef GLSL_TYPE

		BX_ASSERT(false, "Unknown GLSL type? %x", _type);
		return "UNKNOWN GLSL TYPE!";
	}

	const char* glEnumName(GLenum _enum)
	{
#define GLENUM(_ty) case _ty: return #_ty

		switch (_enum)
		{
			GLENUM(GL_TEXTURE);
			GLENUM(GL_RENDERBUFFER);

			GLENUM(GL_INVALID_ENUM);
			GLENUM(GL_INVALID_FRAMEBUFFER_OPERATION);
			GLENUM(GL_INVALID_VALUE);
			GLENUM(GL_INVALID_OPERATION);
			GLENUM(GL_OUT_OF_MEMORY);

			GLENUM(GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT);
			GLENUM(GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT);
//			GLENUM(GL_FRAMEBUFFER_INCOMPLETE_DRAW_BUFFER);
//			GLENUM(GL_FRAMEBUFFER_INCOMPLETE_READ_BUFFER);
			GLENUM(GL_FRAMEBUFFER_UNSUPPORTED);
		}

#undef GLENUM

		BX_WARN(false, "Unknown enum? %x", _enum);
		return "<GLenum?>";
	}

	UniformType::Enum convertGlType(GLenum _type)
	{
		switch (_type)
		{
		case GL_INT:
		case GL_UNSIGNED_INT:
			return UniformType::Sampler;

		case GL_FLOAT:
		case GL_FLOAT_VEC2:
		case GL_FLOAT_VEC3:
		case GL_FLOAT_VEC4:
			return UniformType::Vec4;

		case GL_FLOAT_MAT2:
			break;

		case GL_FLOAT_MAT3:
			return UniformType::Mat3;

		case GL_FLOAT_MAT4:
			return UniformType::Mat4;

		case GL_SAMPLER_2D:
		case GL_SAMPLER_2D_ARRAY:
		case GL_SAMPLER_2D_MULTISAMPLE:

		case GL_INT_SAMPLER_2D:
		case GL_INT_SAMPLER_2D_ARRAY:
		case GL_INT_SAMPLER_2D_MULTISAMPLE:

		case GL_UNSIGNED_INT_SAMPLER_2D:
		case GL_UNSIGNED_INT_SAMPLER_2D_ARRAY:
		case GL_UNSIGNED_INT_SAMPLER_2D_MULTISAMPLE:

		case GL_SAMPLER_2D_SHADOW:
		case GL_SAMPLER_2D_ARRAY_SHADOW:

		case GL_SAMPLER_3D:
		case GL_INT_SAMPLER_3D:
		case GL_UNSIGNED_INT_SAMPLER_3D:

		case GL_SAMPLER_CUBE:
		case GL_INT_SAMPLER_CUBE:
		case GL_UNSIGNED_INT_SAMPLER_CUBE:

		case GL_SAMPLER_CUBE_SHADOW:
		case GL_SAMPLER_CUBE_MAP_ARRAY_SHADOW:

		case GL_SAMPLER_CUBE_MAP_ARRAY:
		case GL_INT_SAMPLER_CUBE_MAP_ARRAY:
		case GL_UNSIGNED_INT_SAMPLER_CUBE_MAP_ARRAY:

		case GL_IMAGE_1D:
		case GL_INT_IMAGE_1D:
		case GL_UNSIGNED_INT_IMAGE_1D:

		case GL_IMAGE_2D:
		case GL_IMAGE_2D_ARRAY:
		case GL_INT_IMAGE_2D:
		case GL_UNSIGNED_INT_IMAGE_2D:

		case GL_IMAGE_3D:
		case GL_INT_IMAGE_3D:
		case GL_UNSIGNED_INT_IMAGE_3D:

		case GL_IMAGE_CUBE:
		case GL_INT_IMAGE_CUBE:
		case GL_UNSIGNED_INT_IMAGE_CUBE:

		case GL_IMAGE_CUBE_MAP_ARRAY:
		case GL_INT_IMAGE_CUBE_MAP_ARRAY:
		case GL_UNSIGNED_INT_IMAGE_CUBE_MAP_ARRAY:
			return UniformType::Sampler;
		};

		BX_ASSERT(false, "Unrecognized GL type 0x%04x.", _type);
		return UniformType::End;
	}

	bool ProgramGL::create(const ShaderGL& _vsh, const ShaderGL* _fsh, uint64_t _cacheId)
	{
		const GLuint fragment = NULL != _fsh ? _fsh->m_id : 0;
		if (0 == _vsh.m_id || (NULL != _fsh && 0 == fragment))
		{
			return false;
		}

		GL_CHECK(m_id = glCreateProgram() );
		if (0 == m_id)
		{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (allowEglGlCall())
			{
				reportEglShaderStatus("glCreateProgram", 0, 0, "program", NULL);
			}
#endif
			return false;
		}
		BX_TRACE("Program create: GL%d: GL%d, GL%d", m_id, _vsh.m_id, fragment);

		const bool cached = s_renderGL->programFetchFromCache(m_id, _cacheId);
		if (!cached)
		{
			GL_CHECK(glAttachShader(m_id, _vsh.m_id) );
			if (0 != fragment)
			{
				GL_CHECK(glAttachShader(m_id, fragment) );
			}
			GL_CHECK(glLinkProgram(m_id) );
			GLint linked = 0;
			GL_CHECK(glGetProgramiv(m_id, GL_LINK_STATUS, &linked) );

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (!allowEglGlCall())
			{
				return false;
			}
#endif
			if (0 == linked)
			{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				reportEglShaderStatus("glGetProgramiv(GL_LINK_STATUS)", GL_LINK_STATUS, m_id
					, NULL != _fsh ? "vertex+fragment" : eglShaderStage(_vsh.m_type), glGetProgramInfoLog);
#else
				char log[1024] = {};
				GL_CHECK(glGetProgramInfoLog(m_id, sizeof(log), NULL, log) );
				BX_TRACE("%d: %s", linked, log);
				GL_CHECK(glDeleteProgram(m_id) );
				m_id = 0;
#endif
				return false;
			}
		}

		init();

		if (!cached
		&&  s_renderGL->m_workaround.m_detachShader)
		{
			// Must be after init, otherwise init might fail to lookup shader
			// info (NVIDIA Tegra 3 OpenGL ES 2.0 14.01003).
			GL_CHECK(glDetachShader(m_id, _vsh.m_id) );
			if (0 != fragment)
			{
				GL_CHECK(glDetachShader(m_id, fragment) );
			}
		}
		return !cached;
	}

	void ProgramGL::destroy(bool _contextAvailable)
	{
		if (NULL != m_constantBuffer)
		{
			UniformBuffer::destroy(m_constantBuffer);
			m_constantBuffer = NULL;
		}
		m_numPredefined = 0;

		if (_contextAvailable && 0 != m_id)
		{
			s_renderGL->setProgram(0);
			GL_CHECK(glDeleteProgram(m_id) );
		}
		m_id = 0;
	}

	void ProgramGL::init()
	{
		GLint activeAttribs  = 0;
		GLint activeUniforms = 0;
		GLint activeBuffers  = 0;

#if BGFX_CONFIG_RENDERER_OPENGL >= 31
		GL_CHECK(glBindFragDataLocation(m_id, 0, "bgfx_FragColor") );
#endif // BGFX_CONFIG_RENDERER_OPENGL >= 31

		GLint max0 = 0;
		GLint max1 = 0;

		bool piqSupported = true
			&& s_extension[Extension::ARB_program_interface_query     ].m_supported
			&& s_extension[Extension::ARB_shader_storage_buffer_object].m_supported
			;

		if (piqSupported)
		{
			GL_CHECK(glGetProgramInterfaceiv(m_id, GL_PROGRAM_INPUT,   GL_ACTIVE_RESOURCES, &activeAttribs ) );
			GL_CHECK(glGetProgramInterfaceiv(m_id, GL_UNIFORM,         GL_ACTIVE_RESOURCES, &activeUniforms) );
			GL_CHECK(glGetProgramInterfaceiv(m_id, GL_BUFFER_VARIABLE, GL_ACTIVE_RESOURCES, &activeBuffers ) );
			GL_CHECK(glGetProgramInterfaceiv(m_id, GL_PROGRAM_INPUT,   GL_MAX_NAME_LENGTH,  &max0          ) );
			GL_CHECK(glGetProgramInterfaceiv(m_id, GL_UNIFORM,         GL_MAX_NAME_LENGTH,  &max1          ) );
		}
		else
		{
			GL_CHECK(glGetProgramiv(m_id, GL_ACTIVE_ATTRIBUTES, &activeAttribs ) );
			GL_CHECK(glGetProgramiv(m_id, GL_ACTIVE_UNIFORMS,   &activeUniforms) );

			GL_CHECK(glGetProgramiv(m_id, GL_ACTIVE_ATTRIBUTE_MAX_LENGTH, &max0) );
			GL_CHECK(glGetProgramiv(m_id, GL_ACTIVE_UNIFORM_MAX_LENGTH,   &max1) );
		}

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		if (!allowEglGlCall())
		{
			return;
		}
#endif
		uint32_t maxLength = bx::max(max0, max1);
		char* name = (char*)BX_STACK_ALLOC(maxLength + 1);

		BX_TRACE("Program %d", m_id);
		BX_TRACE("Attributes (%d):", activeAttribs);
		for (int32_t ii = 0; ii < activeAttribs; ++ii)
		{
			GLint size;
			GLenum type = 0;

			if (piqSupported)
			{
				GL_CHECK(glGetProgramResourceName(m_id, GL_PROGRAM_INPUT, ii, maxLength + 1, &size, name) );
				GLenum typeProp[] = { GL_TYPE };
				GL_CHECK(glGetProgramResourceiv(m_id
					, GL_PROGRAM_INPUT
					, ii
					, BX_COUNTOF(typeProp)
					, typeProp
					, 1
					, NULL
					, (GLint *)&type)
					);
			}
			else
			{
				GL_CHECK(glGetActiveAttrib(m_id, ii, maxLength + 1, NULL, &size, &type, name) );
			}

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (!allowEglGlCall())
			{
				return;
			}
#endif
			BX_TRACE("\t%s %s is at location %d"
				, glslTypeName(type)
				, name
				, glGetAttribLocation(m_id, name)
				);
		}

		m_numPredefined = 0;
		m_numSamplers = 0;

		BX_TRACE("Uniforms (%d):", activeUniforms);
		for (int32_t ii = 0; ii < activeUniforms; ++ii)
		{
			struct VariableInfo
			{
				GLenum type;
				GLint  loc;
				GLint  num;
			};
			VariableInfo vi;
			GLenum props[] = { GL_TYPE, GL_LOCATION, GL_ARRAY_SIZE };

			GLenum gltype;
			GLint num;
			GLint loc;

			if (piqSupported)
			{
				GL_CHECK(glGetProgramResourceiv(m_id
					, GL_UNIFORM
					, ii
					, BX_COUNTOF(props)
					, props
					, BX_COUNTOF(props)
					, NULL
					, (GLint*)&vi
					) );

				GL_CHECK(glGetProgramResourceName(m_id
					, GL_UNIFORM
					, ii
					, maxLength + 1
					, NULL
					, name
					) );

				gltype = vi.type;
				loc    = vi.loc;
				num    = vi.num;
			}
			else
			{
				GL_CHECK(glGetActiveUniform(m_id, ii, maxLength + 1, NULL, &num, &gltype, name) );
				GL_CHECK(loc = glGetUniformLocation(m_id, name) );
			}

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (!allowEglGlCall())
			{
				return;
			}
#endif
			num = bx::max(num, 1);

			int32_t offset = 0;
			const bx::StringView array = bx::strFind(name, '[');
			if (!array.isEmpty() )
			{
				name[array.getPtr() - name] = '\0';
				BX_TRACE("--- %s", name);
				const bx::StringView end = bx::strFind(array.getPtr()+1, ']');
				bx::fromString(&offset, bx::StringView(array.getPtr()+1, end.getPtr() ) );
			}

			switch (gltype)
			{
			case GL_SAMPLER_2D:
			case GL_SAMPLER_2D_ARRAY:
			case GL_SAMPLER_2D_MULTISAMPLE:

			case GL_INT_SAMPLER_2D:
			case GL_INT_SAMPLER_2D_ARRAY:
			case GL_INT_SAMPLER_2D_MULTISAMPLE:

			case GL_UNSIGNED_INT_SAMPLER_2D:
			case GL_UNSIGNED_INT_SAMPLER_2D_ARRAY:
			case GL_UNSIGNED_INT_SAMPLER_2D_MULTISAMPLE:

			case GL_SAMPLER_2D_SHADOW:
			case GL_SAMPLER_2D_ARRAY_SHADOW:

			case GL_SAMPLER_3D:
			case GL_INT_SAMPLER_3D:
			case GL_UNSIGNED_INT_SAMPLER_3D:

			case GL_SAMPLER_CUBE:
			case GL_INT_SAMPLER_CUBE:
			case GL_UNSIGNED_INT_SAMPLER_CUBE:

			case GL_SAMPLER_CUBE_SHADOW:
			case GL_SAMPLER_CUBE_MAP_ARRAY_SHADOW:

			case GL_SAMPLER_CUBE_MAP_ARRAY:
			case GL_INT_SAMPLER_CUBE_MAP_ARRAY:
			case GL_UNSIGNED_INT_SAMPLER_CUBE_MAP_ARRAY:

			case GL_IMAGE_1D:
			case GL_INT_IMAGE_1D:
			case GL_UNSIGNED_INT_IMAGE_1D:

			case GL_IMAGE_2D:
			case GL_INT_IMAGE_2D:
			case GL_UNSIGNED_INT_IMAGE_2D:

			case GL_IMAGE_3D:
			case GL_INT_IMAGE_3D:
			case GL_UNSIGNED_INT_IMAGE_3D:

			case GL_IMAGE_CUBE:
			case GL_INT_IMAGE_CUBE:
			case GL_UNSIGNED_INT_IMAGE_CUBE:

			case GL_IMAGE_CUBE_MAP_ARRAY:
			case GL_INT_IMAGE_CUBE_MAP_ARRAY:
			case GL_UNSIGNED_INT_IMAGE_CUBE_MAP_ARRAY:
				if (m_numSamplers < BX_COUNTOF(m_sampler) )
				{
					BX_TRACE("Sampler #%d at location %d.", m_numSamplers, loc);
					m_sampler[m_numSamplers] = loc;
					m_numSamplers++;
				}
				else
				{
					BX_TRACE("Too many samplers (max: %d)! Sampler at location %d."
							, BX_COUNTOF(m_sampler)
							, loc
							);
				}
				break;

			default:
				break;
			}

			BX_ASSERT(0 != bx::strCmp(name, "bgfx_ndc")
				, "bgfx_ndc was not substituted, it would read as zero."
				);

			PredefinedUniform::Enum predefined = nameToPredefinedUniformEnum(name);
			if (PredefinedUniform::Count != predefined)
			{
				m_predefined[m_numPredefined].m_loc   = loc;
				m_predefined[m_numPredefined].m_count = uint16_t(num);
				m_predefined[m_numPredefined].m_type  = uint8_t(predefined);
				m_numPredefined++;
			}
			else
			{
				const UniformRegInfo* info = s_renderGL->m_uniformReg.find(name);
				BX_WARN(NULL != info, "User defined uniform '%s' is not found, it won't be set.", name);

				if (NULL != info)
				{
					if (NULL == m_constantBuffer)
					{
						m_constantBuffer = UniformBuffer::create(1024);
					}

					UniformType::Enum type = convertGlType(gltype);
					m_constantBuffer->writeUniformHandle(uint8_t(type), 0, info->m_handle, uint16_t(num) );
					m_constantBuffer->write(loc);
					BX_TRACE("store %s %d", name, info->m_handle);
				}
			}

			BX_TRACE("\tuniform %s %s%s is at location %d, size %d, offset %d"
				, glslTypeName(gltype)
				, name
				, PredefinedUniform::Count != predefined ? "*" : ""
				, loc
				, num
				, offset
				);
			BX_UNUSED(offset);
		}

		if (NULL != m_constantBuffer)
		{
			m_constantBuffer->finish();
		}

		if (piqSupported)
		{
			struct VariableInfo
			{
				GLenum type;
			};
			VariableInfo vi;
			GLenum props[] = { GL_TYPE };

			BX_TRACE("Buffers (%d):", activeBuffers);
			for (int32_t ii = 0; ii < activeBuffers; ++ii)
			{
				GL_CHECK(glGetProgramResourceiv(m_id
					, GL_BUFFER_VARIABLE
					, ii
					, BX_COUNTOF(props)
					, props
					, BX_COUNTOF(props)
					, NULL
					, (GLint*)&vi
					) );

				GL_CHECK(glGetProgramResourceName(m_id
					, GL_BUFFER_VARIABLE
					, ii
					, maxLength + 1
					, NULL
					, name
					) );

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				if (!allowEglGlCall())
				{
					return;
				}
#endif
				BX_TRACE("\t%s %s at %d"
					, glslTypeName(vi.type)
					, name
					, 0 //vi.loc
					);
			}
		}

		bx::memSet(m_attributes, 0xff, sizeof(m_attributes) );
		uint32_t used = 0;
		for (uint8_t ii = 0; ii < Attrib::Count; ++ii)
		{
			GLint loc = -1;
			GL_CHECK(loc = glGetAttribLocation(m_id, s_attribName[ii]) );
			if (-1 != loc)
			{
				BX_TRACE("attr %s: %d", s_attribName[ii], loc);
				m_attributes[ii] = loc;
				m_used[used++] = ii;
			}
		}
		BX_ASSERT(used < BX_COUNTOF(m_used), "Out of bounds %d > array size %d.", used, Attrib::Count);
		m_usedCount = (uint8_t)used;

		used = 0;
		for (uint32_t ii = 0, baseVertex = 0; ii < BX_COUNTOF(s_instanceDataName); ++ii, baseVertex += 16)
		{
			GLint loc = -1;
			GL_CHECK(loc = glGetAttribLocation(m_id, s_instanceDataName[ii]) );
			if (-1 != loc)
			{
				BX_TRACE("instance data %s: %d", s_instanceDataName[ii], loc);
				m_instanceData[used]   = loc;
				m_instanceOffset[used] = uint16_t(baseVertex);

				used++;
			}
		}
		BX_ASSERT(used < BX_COUNTOF(m_instanceData)
			, "Out of bounds %d > array size %d."
			, used
			, BX_COUNTOF(m_instanceData)
			);
		m_instanceData[used] = -1;
	}

	void ProgramGL::bindAttributesBegin()
	{
		bx::memCopy(m_unboundUsedAttrib, m_used, sizeof(m_unboundUsedAttrib) );
	}

	void ProgramGL::bindAttributes(const VertexLayout& _layout, uint32_t _baseVertex)
	{
		for (uint32_t ii = 0, iiEnd = m_usedCount; ii < iiEnd; ++ii)
		{
			Attrib::Enum attr = Attrib::Enum(m_used[ii]);
			GLint loc = m_attributes[attr];

			uint8_t num;
			AttribType::Enum type;
			bool normalized;
			bool asInt;
			_layout.decode(attr, num, type, normalized, asInt);

			if (AttribType::Uint10 == type)
			{
				num = 4; // always 4 components on GL
			}

			if (-1 != loc)
			{
				if (UINT16_MAX != _layout.m_attributes[attr])
				{
					lazyEnableVertexAttribArray(loc);
					GL_CHECK(glVertexAttribDivisor(loc, 0) );

					uint32_t baseVertex = _baseVertex*_layout.m_stride + _layout.m_offset[attr];
					if ( (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL >= 30) || s_renderGL->m_gles3)
					&&  !isFloat(type)
					&&  !normalized)
					{
						GL_CHECK(glVertexAttribIPointer(loc
							, num
							, s_attribType[type]
							, _layout.m_stride
							, (void*)(uintptr_t)baseVertex)
							);
					}
					else
					{
						GL_CHECK(glVertexAttribPointer(loc
							, num
							, s_attribType[type]
							, normalized
							, _layout.m_stride
							, (void*)(uintptr_t)baseVertex)
							);
					}

					m_unboundUsedAttrib[ii] = Attrib::Count;
				}
			}
		}
	}

	void ProgramGL::bindInstanceData(uint32_t _stride, uint32_t _baseVertex) const
	{
		for (uint32_t ii = 0; -1 != m_instanceData[ii]; ++ii)
		{
			GLint loc = m_instanceData[ii];
			lazyEnableVertexAttribArray(loc);

			const uint32_t baseVertex = _baseVertex + m_instanceOffset[ii];
			GL_CHECK(glVertexAttribPointer(loc, 4, GL_FLOAT, GL_FALSE, _stride, (void*)(uintptr_t)baseVertex) );
			GL_CHECK(glVertexAttribDivisor(loc, 1) );
		}
	}

	void ProgramGL::bindAttributesEnd()
	{
		for (uint32_t ii = 0, iiEnd = m_usedCount; ii < iiEnd; ++ii)
		{
			if (Attrib::Count != m_unboundUsedAttrib[ii])
			{
				Attrib::Enum attr = Attrib::Enum(m_unboundUsedAttrib[ii]);
				GLint loc = m_attributes[attr];
				lazyDisableVertexAttribArray(loc);
			}
		}

		applyLazyEnabledVertexAttributes();
	}

	void ProgramGL::unbindAttributes()
	{
		for(uint32_t ii = 0, iiEnd = m_usedCount; ii < iiEnd; ++ii)
		{
			if (Attrib::Count == m_unboundUsedAttrib[ii])
			{
				Attrib::Enum attr = Attrib::Enum(m_used[ii]);
				GLint loc = m_attributes[attr];
				lazyDisableVertexAttribArray(loc);
			}
		}
	}

	void ProgramGL::unbindInstanceData() const
	{
		for(uint32_t ii = 0; -1 != m_instanceData[ii]; ++ii)
		{
			GLint loc = m_instanceData[ii];
			lazyDisableVertexAttribArray(loc);
		}
	}

	void IndexBufferGL::destroy()
	{
		if (0 == m_id) return;
		GL_CHECK(glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0) );
		GL_CHECK(glDeleteBuffers(1, &m_id) );
		m_id = 0;
	}

	void VertexBufferGL::destroy()
	{
		if (0 == m_id) return;
		GL_CHECK(glBindBuffer(m_target, 0) );
		GL_CHECK(glDeleteBuffers(1, &m_id) );
		m_id = 0;
	}

	bool TextureGL::init(GLenum _target, uint32_t _width, uint32_t _height, uint32_t _depth, uint8_t _numMips, uint64_t _flags, uint64_t _external)
	{
		m_target  = _target;
		m_numMips = _numMips;
		m_flags   = _flags;
		m_width   = _width;
		m_height  = _height;
		m_depth   = _depth;
		m_currentSamplerHash = UINT32_MAX;
		m_baseLevel = 0;
		m_maxLevel  = -1;

		const bool writeOnly    = 0 != (m_flags&BGFX_TEXTURE_RT_WRITE_ONLY);
		const bool computeWrite = 0 != (m_flags&BGFX_TEXTURE_COMPUTE_WRITE );
		const bool srgb         = 0 != (m_flags&BGFX_TEXTURE_SRGB);
		const bool renderTarget = 0 != (m_flags&BGFX_TEXTURE_RT_MASK);
		const bool textureArray = false
			|| _target == GL_TEXTURE_2D_ARRAY
			|| _target == GL_TEXTURE_CUBE_MAP_ARRAY
			;

		if (0 != _external)
		{
			m_id     = (GLuint)_external;
			m_flags |= BGFX_SAMPLER_INTERNAL_SHARED;

			const TextureFormatInfo& tfi = s_textureFormat[m_textureFormat];
			m_fmt  = srgb ? tfi.m_fmtSrgb : tfi.m_fmt;
			m_type = tfi.m_type;

			return true;
		}

		if (!writeOnly
		|| (renderTarget && textureArray) )
		{
			GL_CHECK(glGenTextures(1, &m_id) );
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (!allowEglGlCall() )
			{
				return false;
			}
#endif
			BX_ASSERT(0 != m_id, "Failed to generate texture id.");
			GL_CHECK(glBindTexture(_target, m_id) );
			GL_CHECK(glPixelStorei(GL_UNPACK_ALIGNMENT, 1) );

			const TextureFormatInfo& tfi = s_textureFormat[m_textureFormat];

			const GLenum fmt = srgb
				? s_textureFormat[m_textureFormat].m_fmtSrgb
				: s_textureFormat[m_textureFormat].m_fmt
				;

			m_fmt  = fmt;
			m_type = tfi.m_type;

			const bool swizzle = true
				&& TextureFormat::BGRA8 == m_requestedFormat
				&& !s_textureFormat[m_requestedFormat].m_supported
				&& !s_renderGL->m_textureSwizzleSupport
				;
			const bool convert = false
				|| m_textureFormat != m_requestedFormat
				|| swizzle
				;

			if (convert)
			{
				m_textureFormat = (uint8_t)TextureFormat::RGBA8;
				const TextureFormatInfo& tfiRgba8 = s_textureFormat[TextureFormat::RGBA8];
				m_fmt  = tfiRgba8.m_fmt;
				m_type = tfiRgba8.m_type;
			}

			const GLenum internalFmt = srgb
				? s_textureFormat[m_textureFormat].m_internalFmtSrgb
				: s_textureFormat[m_textureFormat].m_internalFmt
				;

			m_internalFmt = internalFmt;
			m_numLayers   = textureArray ? _depth : 1;

			if (textureArray)
			{
				GL_CHECK(glTexStorage3D(_target
					, _numMips
					, internalFmt
					, m_width
					, m_height
					, GL_TEXTURE_CUBE_MAP_ARRAY == _target ? _depth*6 : _depth
					) );
				m_immutableStorage = true;
			}
			else if (computeWrite)
			{
				if (_target == GL_TEXTURE_3D)
				{
					GL_CHECK(glTexStorage3D(_target
						, _numMips
						, internalFmt
						, m_width
						, m_height
						, _depth
						) );
				}
				else
				{
					GL_CHECK(glTexStorage2D(_target
						, _numMips
						, internalFmt
						, m_width
						, m_height
						) );
				}
				m_immutableStorage = true;
			}

			setSamplerState(uint32_t(_flags), NULL);

			if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL)
			&&  TextureFormat::BGRA8 == m_requestedFormat
			&&  !s_textureFormat[m_requestedFormat].m_supported
			&&  s_renderGL->m_textureSwizzleSupport)
			{
				GLint swizzleMask[] = { GL_BLUE, GL_GREEN, GL_RED, GL_ALPHA };
				GL_CHECK(glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, swizzleMask) );
			}
		}

		if (renderTarget)
		{
			uint32_t msaaQuality = ( (m_flags&BGFX_TEXTURE_RT_MSAA_MASK)>>BGFX_TEXTURE_RT_MSAA_SHIFT);
			msaaQuality = bx::satSub<uint32_t>(msaaQuality, 1u);
			msaaQuality = bx::min(s_renderGL->m_maxMsaa, msaaQuality == 0 ? 0 : 1<<msaaQuality);
			const bool msaaSample = 0 != (m_flags&BGFX_TEXTURE_MSAA_SAMPLE);

			if (!msaaSample
			&& (0 != msaaQuality || writeOnly)
			&&  !textureArray)
			{
				GL_CHECK(glGenRenderbuffers(1, &m_rbo) );
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				if (!allowEglGlCall() )
				{
					return false;
				}
#endif
				BX_ASSERT(0 != m_rbo, "Failed to generate renderbuffer id.");
				GL_CHECK(glBindRenderbuffer(GL_RENDERBUFFER, m_rbo) );

				if (0 == msaaQuality)
				{
					GL_CHECK(glRenderbufferStorage(GL_RENDERBUFFER
						, s_rboFormat[m_textureFormat]
						, _width
						, _height
						) );
				}
				else if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) || s_renderGL->m_gles3)
				{
					GL_CHECK(glRenderbufferStorageMultisample(GL_RENDERBUFFER
						, msaaQuality
						, s_rboFormat[m_textureFormat]
						, _width
						, _height
						) );
				}

				GL_CHECK(glBindRenderbuffer(GL_RENDERBUFFER, 0) );

				if (writeOnly)
				{
					// This is render buffer, there is no sampling, no need
					// to create texture.
					return false;
				}
			}
		}

		return true;
	}

	void TextureGL::clear(uint8_t _mip, uint8_t _numMips, uint16_t _layer, uint16_t _numLayers)
	{
		if (NULL == glClearTexSubImage)
		{
			return;
		}

		const bool     is3D     = GL_TEXTURE_3D == m_target;
		const uint32_t numSides = m_numLayers * (isCubeMap() ? 6 : 1);

		const uint8_t mipBeg = bx::min<uint8_t>(_mip, m_numMips);
		const uint8_t mipEnd = (UINT8_MAX == _numMips)
			? m_numMips
			: bx::min<uint8_t>(m_numMips, uint8_t(_mip + _numMips) )
			;

		for (uint8_t lod = mipBeg; lod < mipEnd; ++lod)
		{
			const GLsizei mipW = GLsizei(bx::max<uint32_t>(1, m_width  >> lod) );
			const GLsizei mipH = GLsizei(bx::max<uint32_t>(1, m_height >> lod) );

			const GLint   zoffset = is3D ? 0 : GLint(_layer);
			const GLsizei depth   = is3D
				? GLsizei(bx::max<uint32_t>(1, m_depth >> lod) )
				: GLsizei( (UINT16_MAX == _numLayers) ? numSides - _layer : _numLayers)
				;

			GL_CHECK(glClearTexSubImage(m_id, lod, 0, 0, zoffset, mipW, mipH, depth, m_fmt, m_type, NULL) );
		}
	}

	void TextureGL::create(uint16_t _index, const Memory* _mem, uint64_t _flags, uint8_t _skip, uint64_t _external)
	{
		BX_UNUSED(_index);
		bimg::ImageContainer imageContainer;

		if (bimg::imageParse(imageContainer, _mem->data, _mem->size) )
		{
			const uint8_t startLod = bx::min<uint8_t>(_skip, imageContainer.m_numMips-1);

			bimg::TextureInfo ti;
			bimg::imageGetSize(
				  &ti
				, uint16_t(imageContainer.m_width >>startLod)
				, uint16_t(imageContainer.m_height>>startLod)
				, uint16_t(imageContainer.m_depth >>startLod)
				, imageContainer.m_cubeMap
				, 1 < imageContainer.m_numMips
				, imageContainer.m_numLayers
				, imageContainer.m_format
				);
			ti.numMips = bx::min<uint8_t>(imageContainer.m_numMips-startLod, ti.numMips);

			m_requestedFormat  = uint8_t(imageContainer.m_format);
			m_textureFormat    = uint8_t(getViableTextureFormat(imageContainer) );

			const bool computeWrite = 0 != (_flags&BGFX_TEXTURE_COMPUTE_WRITE);
			const bool srgb         = 0 != (_flags&BGFX_TEXTURE_SRGB);
			const bool msaaSample   = 0 != (_flags&BGFX_TEXTURE_MSAA_SAMPLE);
			uint32_t msaaQuality = ( (_flags&BGFX_TEXTURE_RT_MSAA_MASK)>>BGFX_TEXTURE_RT_MSAA_SHIFT);
			msaaQuality = bx::satSub<uint32_t>(msaaQuality, 1u);
			msaaQuality = bx::min(s_renderGL->m_maxMsaa, msaaQuality == 0 ? 0 : 1<<msaaQuality);

			GLenum target = msaaSample ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D;
			if (imageContainer.m_cubeMap)
			{
				target = GL_TEXTURE_CUBE_MAP;
			}
			else if (isVolume(imageContainer) )
			{
				target = GL_TEXTURE_3D;
			}

			const bool textureArray = 1 < ti.numLayers;
			if (textureArray)
			{
				switch (target)
				{
				case GL_TEXTURE_CUBE_MAP:       target = GL_TEXTURE_CUBE_MAP_ARRAY;       break;
				case GL_TEXTURE_2D_MULTISAMPLE: target = GL_TEXTURE_2D_MULTISAMPLE_ARRAY; break;
				default:                        target = GL_TEXTURE_2D_ARRAY;             break;
				}
			}

			m_numLayers = ti.numLayers;
			if (!init(target
				, ti.width
				, ti.height
				, textureArray ? ti.numLayers : ti.depth
				, ti.numMips
				, _flags
				, _external
				) )
			{
				return;
			}

			if (0 != _external)
			{
				return;
			}

			target = isCubeMap()
				? GL_TEXTURE_CUBE_MAP_POSITIVE_X
				: m_target
				;

			const GLenum internalFmt = srgb
				? s_textureFormat[m_textureFormat].m_internalFmtSrgb
				: s_textureFormat[m_textureFormat].m_internalFmt
				;
			const GLenum fmt = srgb
				? s_textureFormat[m_textureFormat].m_fmtSrgb
				: s_textureFormat[m_textureFormat].m_fmt
				;

			const bool swizzle = true
				&& TextureFormat::BGRA8 == m_requestedFormat
				&& !s_textureFormat[m_requestedFormat].m_supported
				&& !s_renderGL->m_textureSwizzleSupport
				;
			const bool compressed = bimg::isCompressed(bimg::TextureFormat::Enum(m_requestedFormat) );
			const bool convert    = false
				|| m_textureFormat != m_requestedFormat
				|| swizzle
				;

			BX_TRACE("Texture%-4s %3d: %s %s(requested: %s), layers %d, %dx%dx%d%s."
				, imageContainer.m_cubeMap ? "Cube" : (isVolume(imageContainer) ? "3D" : "2D")
				, _index
				, getName( (TextureFormat::Enum)m_textureFormat)
				, srgb ? "+sRGB " : ""
				, getName( (TextureFormat::Enum)m_requestedFormat)
				, ti.numLayers
				, ti.width
				, ti.height
				, imageContainer.m_cubeMap ? 6 : (isVolume(imageContainer) ? imageContainer.m_depth : 0)
				, 0 != (m_flags&BGFX_TEXTURE_RT_MASK) ? " (render target)" : ""
				);

			BX_WARN(!convert, "Texture %s%s%s from %s to %s."
				, swizzle ? "swizzle" : ""
				, swizzle&&convert ? " and " : ""
				, convert ? "convert" : ""
				, getName( (TextureFormat::Enum)m_requestedFormat)
				, getName( (TextureFormat::Enum)m_textureFormat)
				);

			uint8_t* temp = NULL;
			if (convert)
			{
				temp = (uint8_t*)bx::alloc(g_allocator, ti.width*ti.height*4);
			}

			const uint16_t numSides = ti.numLayers * (imageContainer.m_cubeMap ? 6 : 1);

			for (uint16_t side = 0; side < numSides; ++side)
			{
				uint32_t width  = ti.width;
				uint32_t height = ti.height;
				uint32_t depth  = ti.depth;
				GLenum imageTarget = imageContainer.m_cubeMap && !textureArray
					? target+side
					: target
					;

				for (uint8_t lod = 0, num = ti.numMips; lod < num; ++lod)
				{
					width  = bx::max(1, width);
					height = bx::max(1, height);
					depth  = isVolume(imageContainer)
						? bx::max(1, depth)
						: side
						;

					bimg::ImageMip mip;
					if (bimg::imageGetRawData(imageContainer, side, lod+startLod, _mem->data, _mem->size, mip) )
					{
						if (compressed
						&& !convert)
						{
							GL_CHECK(compressedTexImage(imageTarget
								, lod
								, internalFmt
								, width
								, height
								, depth
								, 0
								, mip.m_size
								, mip.m_data
								) );
						}
						else
						{
							const uint8_t* data = mip.m_data;

							if (convert)
							{
								imageDecodeToRgba8(
									  g_allocator
									, temp
									, mip.m_data
									, mip.m_width
									, mip.m_height
									, mip.m_width*4
									, mip.m_format
									);
								data = temp;
							}

							GL_CHECK(texImage(imageTarget
								, msaaQuality
								, lod
								, internalFmt
								, width
								, height
								, depth
								, 0
								, fmt
								, m_type
								, data
								) );
						}
					}
					else if (!computeWrite)
					{
						if (compressed
						&& !convert)
						{
							uint32_t size = bx::max<uint32_t>(1, (width  + 3)>>2)
										  * bx::max<uint32_t>(1, (height + 3)>>2)
										  * 4*4* bimg::getBitsPerPixel(bimg::TextureFormat::Enum(m_textureFormat) )/8
										  ;

							GL_CHECK(compressedTexImage(imageTarget
								, lod
								, internalFmt
								, width
								, height
								, depth
								, 0
								, size
								, NULL
								) );
						}
						else
						{
							GL_CHECK(texImage(imageTarget
								, msaaQuality
								, lod
								, internalFmt
								, width
								, height
								, depth
								, 0
								, fmt
								, m_type
								, NULL
								) );
						}
					}

					width  >>= 1;
					height >>= 1;
					depth  >>= 1;
				}
			}

			GLint mapping[4] = {
				s_textureFormat[m_textureFormat].m_mapping[0],
				s_textureFormat[m_textureFormat].m_mapping[1],
				s_textureFormat[m_textureFormat].m_mapping[2],
				s_textureFormat[m_textureFormat].m_mapping[3],
			};
			if (s_renderGL->m_textureSwizzleSupport
			&& (-1 != mapping[0] || -1 != mapping[1] || -1 != mapping[2] || -1 != mapping[3]) )
			{
				mapping[0] = -1 == mapping[0] ? GL_RED   : mapping[0];
				mapping[1] = -1 == mapping[1] ? GL_GREEN : mapping[1];
				mapping[2] = -1 == mapping[2] ? GL_BLUE  : mapping[2];
				mapping[3] = -1 == mapping[3] ? GL_ALPHA : mapping[3];

				GL_CHECK(glTexParameteriv(m_target, GL_TEXTURE_SWIZZLE_RGBA, mapping));
			}

			if (NULL != temp)
			{
				bx::free(g_allocator, temp);
			}
		}

		GL_CHECK(glBindTexture(m_target, 0) );
	}

	void TextureGL::destroy()
	{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		s_renderGL->setEglTextureContentFault(*this, 0);
#endif
		s_renderGL->m_textureViewStateCache.invalidateWithParent(uint16_t(this - s_renderGL->m_textures) );

		if (0 == (m_flags & BGFX_SAMPLER_INTERNAL_SHARED)
		&&  0 != m_id)
		{
			GL_CHECK(glBindTexture(m_target, 0) );
			GL_CHECK(glDeleteTextures(1, &m_id) );
			m_id = 0;
		}

		if (0 != m_rbo)
		{
			GL_CHECK(glDeleteRenderbuffers(1, &m_rbo) );
			m_rbo = 0;
		}
	}

	void TextureGL::overrideInternal(uintptr_t _ptr)
	{
		destroy();
		m_flags |= BGFX_SAMPLER_INTERNAL_SHARED;
		m_id = (GLuint)_ptr;
	}

	void TextureGL::update(uint8_t _side, uint8_t _mip, const Rect& _rect, uint16_t _z, uint16_t _depth, uint16_t _pitch, const Memory* _mem)
	{
		const bimg::ImageBlockInfo& blockInfo = bimg::getBlockInfo(bimg::TextureFormat::Enum(m_requestedFormat) );
		const bool compressed = bimg::isCompressed(bimg::TextureFormat::Enum(m_requestedFormat) );
		const uint32_t bpp = bimg::getBitsPerPixel(bimg::TextureFormat::Enum(m_textureFormat) );

		uint32_t rectPitch = _rect.m_width*bpp/8;
		uint32_t srcPitch  = UINT16_MAX == _pitch ? rectPitch : _pitch;

		GL_CHECK(glBindTexture(m_target, m_id) );
		GL_CHECK(glPixelStorei(GL_UNPACK_ALIGNMENT, 1) );

		const bool cubeArray = GL_TEXTURE_CUBE_MAP_ARRAY == m_target;

		GLenum target = isCubeMap() && !cubeArray
			? GLenum(GL_TEXTURE_CUBE_MAP_POSITIVE_X + _side)
			: m_target
			;

		const uint16_t zOffset = cubeArray
			? uint16_t(_z*6 + _side)
			: _z
			;

		const bool swizzle = true
			&& TextureFormat::BGRA8 == m_requestedFormat
			&& !s_textureFormat[m_requestedFormat].m_supported
			&& !s_renderGL->m_textureSwizzleSupport
			;
		const bool unpackRowLength = !!BGFX_CONFIG_RENDERER_OPENGL || s_extension[Extension::EXT_unpack_subimage].m_supported;
		const bool convert         = false
			|| m_textureFormat != m_requestedFormat
			|| swizzle
			;

		Rect rect;
		rect.setIntersect(_rect
			, {
				0, 0,
				uint16_t(bx::max(1u, m_width  >> _mip) ),
				uint16_t(bx::max(1u, m_height >> _mip) ),
			});

		uint32_t width  = rect.m_width;
		uint32_t height = rect.m_height;

		if (compressed
		&& !convert)
		{
			const uint32_t numBlocksX = (width + blockInfo.blockWidth - 1) / blockInfo.blockWidth;
			rectPitch = numBlocksX * blockInfo.blockSize;
			srcPitch  = UINT16_MAX == _pitch ? rectPitch : _pitch;
		}

		uint8_t* temp = NULL;
		if (convert
		||  !unpackRowLength
		||  (compressed && UINT16_MAX != _pitch && srcPitch != rectPitch) )
		{
			temp = (uint8_t*)bx::alloc(g_allocator, rectPitch*height);
		}
		else if (unpackRowLength
		     &&  !compressed)
		{
			GL_CHECK(glPixelStorei(GL_UNPACK_ROW_LENGTH, srcPitch*8/bpp) );
		}

		if (compressed
		&& !convert)
		{
			const uint8_t* data = _mem->data;

			const uint32_t numBlocksY = (height + blockInfo.blockHeight - 1) / blockInfo.blockHeight;

			if (NULL != temp)
			{
				bimg::imageCopy(temp, numBlocksY, srcPitch, 1, data, rectPitch);
				data = temp;
			}
			const GLenum internalFmt = (0 != (m_flags & BGFX_TEXTURE_SRGB) )
				? s_textureFormat[m_textureFormat].m_internalFmtSrgb
				: s_textureFormat[m_textureFormat].m_internalFmt
				;
			GL_CHECK(compressedTexSubImage(target
				, _mip
				, rect.m_x
				, rect.m_y
				, zOffset
				, rect.m_width
				, rect.m_height
				, _depth
				, internalFmt
				, rectPitch*numBlocksY
				, data
				) );
		}
		else
		{
			const uint8_t* data = _mem->data;

			if (convert)
			{
				bimg::imageDecodeToRgba8(g_allocator, temp, data, width, height, rectPitch, bimg::TextureFormat::Enum(m_requestedFormat) );
				data = temp;
				srcPitch = rectPitch;
			}

			if (BX_IGNORE_C4127(true
			&&  !unpackRowLength
			&&  !convert) )
			{
				bimg::imageCopy(temp, width, height, 1, bpp, srcPitch, data);
				data = temp;
			}

			GL_CHECK(texSubImage(target
				, _mip
				, rect.m_x
				, rect.m_y
				, zOffset
				, rect.m_width
				, rect.m_height
				, _depth
				, m_fmt
				, m_type
				, data
				) );
		}

		if (!convert
		&&  unpackRowLength)
		{
			GL_CHECK(glPixelStorei(GL_UNPACK_ROW_LENGTH, 0) );
		}

		if (NULL != temp)
		{
			bx::free(g_allocator, temp);
		}
	}

	void TextureGL::setSamplerState(uint32_t _flags, const float _rgba[4])
	{
		if (!s_renderGL->m_gles3
		&&  !s_textureFilter[m_textureFormat])
		{
			// Force point sampling when texture format doesn't support linear sampling.
			_flags &= ~(0
				| BGFX_SAMPLER_MIN_MASK
				| BGFX_SAMPLER_MAG_MASK
				| BGFX_SAMPLER_MIP_MASK
				);
			_flags |= 0
				| BGFX_SAMPLER_MIN_POINT
				| BGFX_SAMPLER_MAG_POINT
				| BGFX_SAMPLER_MIP_POINT
				;
		}

		const uint32_t flags = (0 != (BGFX_SAMPLER_INTERNAL_DEFAULT & _flags) ? m_flags : _flags) & BGFX_SAMPLER_BITS_MASK;

		bool hasBorderColor = false;
		bx::HashMurmur2A murmur;
		murmur.begin();
		murmur.add(flags);
		if (NULL != _rgba)
		{
			if (BGFX_SAMPLER_U_BORDER == (flags & BGFX_SAMPLER_U_BORDER)
			||  BGFX_SAMPLER_V_BORDER == (flags & BGFX_SAMPLER_V_BORDER)
			||  BGFX_SAMPLER_W_BORDER == (flags & BGFX_SAMPLER_W_BORDER) )
			{
				murmur.add(_rgba, 16);
				hasBorderColor = true;
			}
		}
		uint32_t hash = murmur.end();

		if (hash != m_currentSamplerHash)
		{
			const GLenum  target     = m_target == GL_TEXTURE_2D_MULTISAMPLE ? GL_TEXTURE_2D : m_target;
			const GLenum  targetMsaa = m_target;
			const uint8_t numMips    = m_numMips;

			GL_CHECK(glTexParameteri(target, GL_TEXTURE_WRAP_S, s_textureAddress[(flags&BGFX_SAMPLER_U_MASK)>>BGFX_SAMPLER_U_SHIFT]) );
			GL_CHECK(glTexParameteri(target, GL_TEXTURE_WRAP_T, s_textureAddress[(flags&BGFX_SAMPLER_V_MASK)>>BGFX_SAMPLER_V_SHIFT]) );

			if (1 < numMips
			&& (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) || s_renderGL->m_gles3 || s_extension[Extension::APPLE_texture_max_level].m_supported) )
			{
				GL_CHECK(glTexParameteri(targetMsaa, GL_TEXTURE_MAX_LEVEL, numMips-1) );
				m_maxLevel = -1;
			}

			if (target == GL_TEXTURE_3D)
			{
				GL_CHECK(glTexParameteri(target, GL_TEXTURE_WRAP_R, s_textureAddress[(flags&BGFX_SAMPLER_W_MASK)>>BGFX_SAMPLER_W_SHIFT]) );
			}

			GLenum magFilter;
			GLenum minFilter;
			getFilters(flags, 1 < numMips, magFilter, minFilter);
			GL_CHECK(glTexParameteri(target, GL_TEXTURE_MAG_FILTER, magFilter) );
			GL_CHECK(glTexParameteri(target, GL_TEXTURE_MIN_FILTER, minFilter) );

			if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) )
			{
				GL_CHECK(glTexParameterf(target, GL_TEXTURE_LOD_BIAS, float(BGFX_CONFIG_MIP_LOD_BIAS) ) );
			}

			if (s_renderGL->m_borderColorSupport
			&&  hasBorderColor)
			{
				GL_CHECK(glTexParameterfv(target, GL_TEXTURE_BORDER_COLOR, _rgba) );
			}

			if (0 != (flags & (BGFX_SAMPLER_MIN_ANISOTROPIC|BGFX_SAMPLER_MAG_ANISOTROPIC) )
			&&  0.0f < s_renderGL->m_maxAnisotropy)
			{
				GL_CHECK(glTexParameterf(target, GL_TEXTURE_MAX_ANISOTROPY_EXT, s_renderGL->m_maxAnisotropy) );
			}

			if (s_renderGL->m_gles3
			||  s_renderGL->m_shadowSamplersSupport)
			{
				const uint32_t cmpFunc = (flags&BGFX_SAMPLER_COMPARE_MASK)>>BGFX_SAMPLER_COMPARE_SHIFT;
				if (0 == cmpFunc)
				{
					GL_CHECK(glTexParameteri(target, GL_TEXTURE_COMPARE_MODE, GL_NONE) );
				}
				else
				{
					GL_CHECK(glTexParameteri(target, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE) );
					GL_CHECK(glTexParameteri(target, GL_TEXTURE_COMPARE_FUNC, s_cmpFunc[cmpFunc]) );
				}
			}

			m_currentSamplerHash = hash;
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (!allowEglGlCall())
			{
				m_currentSamplerHash = UINT32_MAX;
			}
#endif
		}
	}

	GLenum TextureGL::getViewTarget(uint16_t _numLayers, bool _layered) const
	{
		switch (m_target)
		{
		case GL_TEXTURE_2D_ARRAY:
		case GL_TEXTURE_CUBE_MAP:
		case GL_TEXTURE_CUBE_MAP_ARRAY:
			if (_layered)
			{
				return GL_TEXTURE_2D_ARRAY;
			}

			if (1 == _numLayers)
			{
				return GL_TEXTURE_2D;
			}

			if (!isCubeMap() )
			{
				return GL_TEXTURE_2D_ARRAY;
			}

			return 6 == _numLayers
				? GL_TEXTURE_CUBE_MAP
				: GL_TEXTURE_CUBE_MAP_ARRAY
				;

		default:
			break;
		}

		return m_target;
	}

	GLuint TextureGL::getViewId(uint8_t _firstMip, uint8_t _numMips, uint16_t _firstLayer, uint16_t _numLayers, GLenum* _target, bool _layered)
	{
		const uint16_t facesPerLayer = isCubeMap() ? 6 : 1;
		const uint8_t  firstMip      = bx::min<uint8_t>(_firstMip, uint8_t(m_numMips - 1) );
		const uint8_t  numMips       = bx::min<uint8_t>(_numMips, uint8_t(m_numMips - firstMip) );
		const uint16_t numLayers0    = uint16_t(bx::max<uint32_t>(m_numLayers, 1) * facesPerLayer);
		const uint16_t firstLayer    = bx::min<uint16_t>(_firstLayer, uint16_t(numLayers0 - 1) );
		const uint16_t numLayers     = bx::min<uint16_t>(_numLayers, uint16_t(numLayers0 - firstLayer) );

		const bool fullRange = 0 == firstMip
			&& numMips   >= m_numMips
			&& 0 == firstLayer
			&& numLayers >= numLayers0
			;

		const GLenum target = getViewTarget(numLayers, _layered);

		const bool cubeAligned = GL_TEXTURE_2D == target
			|| GL_TEXTURE_2D_ARRAY == target
			|| (0 == firstLayer%facesPerLayer && 0 == numLayers%facesPerLayer)
			;

		if (fullRange
		|| !s_renderGL->m_textureViewSupported
		|| !m_immutableStorage
		||  GL_ZERO == m_internalFmt
		|| !cubeAligned
		||  NULL == glTextureView)
		{
			if (NULL != _target)
			{
				*_target = m_target;
			}

			return m_id;
		}

		if (NULL != _target)
		{
			*_target = target;
		}

		const uint16_t parent = uint16_t(this - s_renderGL->m_textures);

		const uint64_t key = 0
			| (uint64_t(parent)     << 48)
			| (uint64_t(_layered)   << 47)
			| (uint64_t(firstMip)   << 40)
			| (uint64_t(numMips)    << 32)
			| (uint64_t(firstLayer) << 16)
			| (uint64_t(numLayers)  <<  0)
			;

		GLuint viewId = s_renderGL->m_textureViewStateCache.find(key).idx;
		if (0 != viewId)
		{
			return viewId;
		}

		GL_CHECK(glGenTextures(1, &viewId) );
		GL_CHECK(glTextureView(viewId
			, target
			, m_id
			, m_internalFmt
			, firstMip
			, numMips
			, firstLayer
			, numLayers
			) );
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		if (!allowEglGlCall())
		{
			releaseEglFailedSetupObject("glDeleteTextures", glDeleteTextures, viewId);
			return 0;
		}
#endif
		s_renderGL->m_textureViewStateCache.add(key, TextureViewGL{viewId}, parent);

		return viewId;
	}

	void TextureGL::commit(uint32_t _stage, uint32_t _flags, const float _palette[][4], uint8_t _firstMip, uint8_t _numMips, uint16_t _firstLayer, uint16_t _numLayers)
	{
		const uint32_t flags = 0 == (BGFX_SAMPLER_INTERNAL_DEFAULT & _flags)
			? _flags
			: uint32_t(m_flags)
			;
		const uint32_t index = (flags & BGFX_SAMPLER_BORDER_COLOR_MASK) >> BGFX_SAMPLER_BORDER_COLOR_SHIFT;

		GLenum target = m_target;
		const GLuint id = getViewId(_firstMip, _numMips, _firstLayer, _numLayers, &target);

		GL_CHECK(glActiveTexture(GL_TEXTURE0+_stage) );
		GL_CHECK(glBindTexture(target, id) );
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		if (!allowEglGlCall())
		{
			return;
		}
#endif

		m_depthStencilTexturing |= 0 != (flags & BGFX_SAMPLER_SAMPLE_STENCIL);

		if (m_depthStencilTexturing)
		{
			BX_WARN(s_renderGL->m_depthStencilTexturingSupported
				, "BGFX_SAMPLER_SAMPLE_STENCIL requires OpenGL 4.3, OpenGL ES 3.1 or GL_ARB_stencil_texturing; sampling depth instead."
				);

			if (s_renderGL->m_depthStencilTexturingSupported)
			{
				GL_CHECK(glTexParameteri(target, GL_DEPTH_STENCIL_TEXTURE_MODE, 0 != (flags & BGFX_SAMPLER_SAMPLE_STENCIL)
					? GL_STENCIL_INDEX
					: GL_DEPTH_COMPONENT
					) );
			}
		}

		if (s_renderGL->m_samplerObjectSupport)
		{
			s_renderGL->setSamplerState(_stage, m_numMips, flags, _palette[index]);
		}
		else
		{
			setSamplerState(flags, _palette[index]);
		}

		if (id == m_id
		&&  1 < m_numMips
		&&  GL_TEXTURE_2D_MULTISAMPLE != m_target
		&& (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL >= 30) || s_renderGL->m_gles3) )
		{
			const uint8_t firstMip = bx::min<uint8_t>(_firstMip, uint8_t(m_numMips - 1) );
			const uint8_t numMips  = bx::min<uint8_t>(_numMips, uint8_t(m_numMips - firstMip) );
			const int32_t baseLevel = int32_t(firstMip);
			const int32_t maxLevel  = int32_t(firstMip + numMips - 1);

			if (m_baseLevel != baseLevel
			||  m_maxLevel  != maxLevel)
			{
				GL_CHECK(glTexParameteri(m_target, GL_TEXTURE_BASE_LEVEL, baseLevel) );
				GL_CHECK(glTexParameteri(m_target, GL_TEXTURE_MAX_LEVEL,  maxLevel) );
				m_baseLevel = baseLevel;
				m_maxLevel  = maxLevel;
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				if (!allowEglGlCall())
				{
					m_baseLevel = -1;
					m_maxLevel = -1;
				}
#endif
			}
		}
	}

	void TextureGL::resolve(uint8_t _resolve) const
	{
		const bool renderTarget = 0 != (m_flags&BGFX_TEXTURE_RT_MASK);
		if (renderTarget
		&&  1 < m_numMips
		&&  0 != (_resolve & BGFX_RESOLVE_AUTO_GEN_MIPS) )
		{
			GL_CHECK(glBindTexture(m_target, m_id) );
			GL_CHECK(glGenerateMipmap(m_target) );
			GL_CHECK(glBindTexture(m_target, 0) );
		}
	}

	void strins(char* _str, const char* _insert)
	{
		size_t len = bx::strLen(_insert);
		bx::memMove(&_str[len], _str, bx::strLen(_str)+1);
		bx::memCopy(_str, _insert, len);
	}

	static bx::StringView patchNdcConstant(
		  const bx::StringView& _code
		, char* _temp
		, int32_t _tempLen
		)
	{
		for (bx::LineReader reader(_code); !reader.isDone(); )
		{
			const bx::StringView line = reader.next();
			const bx::StringView trim = bx::strLTrimSpace(line);

			if (0 != bx::strCmp(trim, "uniform", 7)
			||  bx::findIdentifierMatch(line, "bgfx_ndc").isEmpty() )
			{
				continue;
			}

			const bx::StringView semi = bx::strFind(line, ';');
			if (semi.isEmpty() )
			{
				BX_ASSERT(false, "bgfx_ndc declaration is not terminated on one line.");
				break;
			}

			const bx::StringView keep(trim.getPtr()+7, semi.getPtr() );

			const float ndc[4] =
			{
				g_caps.homogeneousDepth  ?  2.0f :  1.0f,
				g_caps.homogeneousDepth  ?  1.0f :  0.0f,
				g_caps.originBottomLeft  ?  1.0f : -1.0f,
				g_caps.homogeneousDepth  ?  0.5f :  1.0f,
			};

			bx::ErrorAssert err;
			bx::StaticMemoryBlockWriter writer(_temp, _tempLen);

			bx::write(&writer, _code.getPtr(), int32_t(trim.getPtr() - _code.getPtr() ), &err);
			bx::write(&writer, "const", &err);
			bx::write(&writer, keep.getPtr(), keep.getLength(), &err);
			bx::write(&writer, &err
				, "=vec4(%f, %f, %f, %f)"
				, ndc[0]
				, ndc[1]
				, ndc[2]
				, ndc[3]
				);
			bx::write(&writer, semi.getPtr(), int32_t(_code.getTerm() - semi.getPtr() ), &err);
			bx::write(&writer, '\0', &err);

			return bx::StringView(_temp);
		}

		return _code;
	}

#if BGFX_CONFIG_GL_NORMALIZE_NDC_CONVENTIONS
	static bx::StringView patchNdcConventions(
		  const bx::StringView& _code
		, GLenum _type
		, char* _temp
		, int32_t _tempLen
		)
	{
		bx::StringView prologue(_code);
		prologue.set(_code.getPtr(), _code.getPtr() );

		for (bx::LineReader reader(_code); !reader.isDone(); )
		{
			const bx::StringView line = reader.next();
			const bx::StringView trim = bx::strLTrimSpace(line);

			if (!trim.isEmpty()
			&&  0 != bx::strCmp(trim, "//",         2)
			&&  0 != bx::strCmp(trim, "#version",   8)
			&&  0 != bx::strCmp(trim, "#extension", 10)
			&&  0 != bx::strCmp(trim, "precision",  9) )
			{
				break;
			}

			prologue.set(_code.getPtr(), line.getTerm() );
		}

		const char* split = prologue.getTerm();
		if (split < _code.getPtr()
		||  split > _code.getTerm() )
		{
			split = _code.getPtr();
		}

		bx::ErrorAssert err;
		bx::StaticMemoryBlockWriter writer(_temp, _tempLen);

		bx::write(&writer, _code.getPtr(), int32_t(split - _code.getPtr() ), &err);
		bx::write(&writer, "\n", &err);

		if (bx::findIdentifierMatch(_code, "bgfx_indirectArgBase").isEmpty() )
		{
			bx::write(&writer, "uniform vec4 bgfx_indirectArgBase;\n", &err);
		}

		if (GL_VERTEX_SHADER == _type)
		{
			bx::write(&writer, "#define main bgfx_ndcMain\n", &err);
			bx::write(&writer, split, int32_t(_code.getTerm() - split), &err);
			bx::write(&writer
				, "\n#undef main\n"
				  "void main()\n"
				  "{\n"
				  "\tbgfx_ndcMain();\n"
				  "\tif (0.0 != bgfx_indirectArgBase.w)\n"
				  "\t{\n"
				  "\t\tgl_Position.z = gl_Position.z*2.0 - gl_Position.w;\n"
				  "\t\tgl_Position.y = 0.0 > bgfx_indirectArgBase.w ? -gl_Position.y : gl_Position.y;\n"
				  "\t}\n"
				  "}\n"
				, &err
				);
		}
		else
		{
			bx::write(&writer
				, "#define bgfx_ndcFragCoord vec4(gl_FragCoord.x"
				  ", 0.0 < bgfx_indirectArgBase.w ? bgfx_indirectArgBase.w - gl_FragCoord.y : gl_FragCoord.y"
				  ", gl_FragCoord.z, gl_FragCoord.w)\n"
				, &err
				);

			bx::StringView body(split, _code.getTerm() );
			for (bx::StringView found = bx::findIdentifierMatch(body, "gl_FragCoord")
				; !found.isEmpty()
				; found = bx::findIdentifierMatch(body, "gl_FragCoord")
				)
			{
				bx::write(&writer, body.getPtr(), int32_t(found.getPtr() - body.getPtr() ), &err);
				bx::write(&writer, "bgfx_ndcFragCoord", &err);
				body.set(found.getTerm(), _code.getTerm() );
			}

			bx::write(&writer, body.getPtr(), body.getLength(), &err);
		}

		bx::write(&writer, '\0', &err);

		return bx::StringView(_temp);
	}
#endif // BGFX_CONFIG_GL_NORMALIZE_NDC_CONVENTIONS

	void ShaderGL::create(const Memory* _mem)
	{
		bx::MemoryReader reader(_mem->data, _mem->size);
		m_hash = bx::hash<bx::HashMurmur2A>(_mem->data, _mem->size);

		bx::ErrorAssert err;

		uint32_t magic;
		bx::read(&reader, magic, &err);

		if (isShaderType(magic, 'C') )
		{
			m_type = GL_COMPUTE_SHADER;
		}
		else if (isShaderType(magic, 'F') )
		{
			m_type = GL_FRAGMENT_SHADER;
		}
		else if (isShaderType(magic, 'V') )
		{
			m_type = GL_VERTEX_SHADER;
		}

		uint32_t hashIn;
		bx::read(&reader, hashIn, &err);

		uint32_t hashOut;

		if (isShaderVerLess(magic, 6) )
		{
			hashOut = hashIn;
		}
		else
		{
			bx::read(&reader, hashOut, &err);
		}

		uint16_t count;
		bx::read(&reader, count, &err);

		BX_TRACE("%s Shader consts %d"
			, getShaderTypeName(magic)
			, count
			);

		for (uint32_t ii = 0; ii < count; ++ii)
		{
			uint8_t nameSize = 0;
			bx::read(&reader, nameSize, &err);

			char name[256];
			bx::read(&reader, &name, nameSize, &err);
			name[nameSize] = '\0';

			uint8_t type;
			bx::read(&reader, type, &err);

			uint8_t num;
			bx::read(&reader, num, &err);

			uint16_t regIndex;
			bx::read(&reader, regIndex, &err);

			uint16_t regCount;
			bx::read(&reader, regCount, &err);

			if (!isShaderVerLess(magic, 8) )
			{
				uint16_t texInfo = 0;
				bx::read(&reader, texInfo, &err);
			}

			if (!isShaderVerLess(magic, 10) )
			{
				uint16_t texFormat = 0;
				bx::read(&reader, texFormat, &err);
			}
		}

		uint32_t shaderSize;
		bx::read(&reader, shaderSize, &err);

		GL_CHECK(m_id = glCreateShader(m_type) );
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		if (!allowEglGlCall())
		{
			return;
		}
		if (0 == m_id)
		{
			reportEglShaderStatus("glCreateShader", 0, 0, eglShaderStage(m_type), NULL);
			return;
		}
#else
		BX_WARN(0 != m_id, "Failed to create shader.");
#endif

		bx::StringView code( (const char*)reader.getDataPtr(), shaderSize);

		if (0 != m_id)
		{
			if (GL_COMPUTE_SHADER != m_type
			&&  0 != bx::strCmp(code, "#version", 8) ) // #2000
			{
				int32_t tempLen = code.getLength() + (4<<10);
				char* temp = (char*)BX_STACK_ALLOC(tempLen);
				bx::StaticMemoryBlockWriter writer(temp, tempLen);

				if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGLES)
				&&  !s_renderGL->m_gles3)
				{
					bx::write(&writer
						, "#define centroid\n"
						  "#define flat\n"
						  "#define noperspective\n"
						  "#define smooth\n"
						, &err
						);

					bool usesDerivatives = s_extension[Extension::OES_standard_derivatives].m_supported
						&& !bx::findIdentifierMatch(code, s_OES_standard_derivatives).isEmpty()
						;

					const bool usesFragData         = !bx::findIdentifierMatch(code, "gl_FragData").isEmpty();
					const bool usesFragDepth        = !bx::findIdentifierMatch(code, "gl_FragDepth").isEmpty();
					const bool usesShadowSamplers   = !bx::findIdentifierMatch(code, s_EXT_shadow_samplers).isEmpty();
					const bool usesTextureLod       = !bx::findIdentifierMatch(code, s_EXT_shader_texture_lod).isEmpty();
					const bool usesFragmentOrdering = !bx::findIdentifierMatch(code, "beginFragmentShaderOrdering").isEmpty();

					const bool usesTexture3D = true
						&& s_extension[Extension::OES_texture_3D].m_supported
						&& !bx::findIdentifierMatch(code, s_texture3D).isEmpty()
						;

					if (usesDerivatives)
					{
						bx::write(&writer, "#extension GL_OES_standard_derivatives : enable\n", &err);
					}

					if (usesFragData)
					{
						BX_WARN(s_extension[Extension::EXT_draw_buffers  ].m_supported
							||  s_extension[Extension::WEBGL_draw_buffers].m_supported
							, "EXT_draw_buffers is used but not supported by GLES2 driver."
							);
						bx::write(&writer, "#extension GL_EXT_draw_buffers : enable\n", &err);
					}

					bool insertFragDepth = false;
					if (usesFragDepth)
					{
						BX_WARN(s_extension[Extension::EXT_frag_depth].m_supported, "EXT_frag_depth is used but not supported by GLES2 driver.");
						if (s_extension[Extension::EXT_frag_depth].m_supported)
						{
							bx::write(&writer
								, "#extension GL_EXT_frag_depth : enable\n"
								  "#define bgfx_FragDepth gl_FragDepthEXT\n"
								, &err
								);

							char str[128];
							bx::snprintf(str, BX_COUNTOF(str), "%s float gl_FragDepthEXT;\n"
								, s_extension[Extension::OES_fragment_precision_high].m_supported ? "highp" : "mediump"
								);
							bx::write(&writer, str, &err);
						}
						else
						{
							insertFragDepth = true;
						}
					}

					if (usesShadowSamplers)
					{
						if (s_renderGL->m_shadowSamplersSupport)
						{
							bx::write(&writer
								, "#extension GL_EXT_shadow_samplers : enable\n"
								  "#define shadow2D shadow2DEXT\n"
								  "#define shadow2DProj shadow2DProjEXT\n"
								, &err
								);
						}
						else
						{
							bx::write(&writer
								, "#define sampler2DShadow sampler2D\n"
								  "#define shadow2D(_sampler, _coord) step(_coord.z, texture2D(_sampler, _coord.xy).x)\n"
								  "#define shadow2DProj(_sampler, _coord) step(_coord.z/_coord.w, texture2DProj(_sampler, _coord).x)\n"
								, &err
								);
						}
					}

					if (usesTexture3D)
					{
						bx::write(&writer, "#extension GL_OES_texture_3D : enable\n", &err);
					}

					if (usesTextureLod)
					{
						BX_WARN(s_extension[Extension::ARB_shader_texture_lod].m_supported
							|| s_extension[Extension::EXT_shader_texture_lod].m_supported
							, "(ARB|EXT)_shader_texture_lod is used but not supported by GLES2 driver."
							);

						if (s_extension[Extension::ARB_shader_texture_lod].m_supported)
						{
							bx::write(&writer
								, "#extension GL_ARB_shader_texture_lod : enable\n"
								  "#define texture2DLod      texture2DLodARB\n"
								  "#define texture2DProjLod  texture2DProjLodARB\n"
								  "#define textureCubeLod    textureCubeLodARB\n"
								  "#define texture2DGrad     texture2DGradARB\n"
								  "#define texture2DProjGrad texture2DProjGradARB\n"
								  "#define textureCubeGrad   textureCubeGradARB\n"
								, &err
								);
						}
						else
						{
							if (s_extension[Extension::EXT_shader_texture_lod].m_supported)
							{
								bx::write(&writer
									, "#extension GL_EXT_shader_texture_lod : enable\n"
									  "#define texture2DLod     texture2DLodEXT\n"
									  "#define texture2DProjLod texture2DProjLodEXT\n"
									  "#define textureCubeLod   textureCubeLodEXT\n"
									, &err
									);
							}
							else
							{
								bx::write(&writer
									, "#define texture2DLod(_sampler, _coord, _level) texture2D(_sampler, _coord)\n"
									  "#define texture2DProjLod(_sampler, _coord, _level) texture2DProj(_sampler, _coord)\n"
									  "#define textureCubeLod(_sampler, _coord, _level) textureCube(_sampler, _coord)\n"
									, &err
									);
							}
						}
					}

					if (usesFragmentOrdering)
					{
						if (s_extension[Extension::INTEL_fragment_shader_ordering].m_supported)
						{
							bx::write(&writer, "#extension GL_INTEL_fragment_shader_ordering : enable\n", &err);
						}
						else
						{
							bx::write(&writer, "#define beginFragmentShaderOrdering()\n", &err);
						}
					}

					bx::write(&writer, &err, "precision %s float;\n"
						, m_type == GL_FRAGMENT_SHADER ? "mediump" : "highp"
						);

					bx::write(&writer, code, &err);
					bx::write(&writer, '\0', &err);

					if (insertFragDepth)
					{
						bx::StringView shader(temp);
						bx::StringView entry = bx::strFind(shader, "void main ()");
						if (!entry.isEmpty() )
						{
							entry.set(entry.getTerm(), shader.getTerm() );
							bx::StringView brace = bx::strFind(entry, "{");
							if (!brace.isEmpty() )
							{
								bx::StringView block = bx::strFindBlock(bx::StringView(brace.getPtr(), shader.getTerm() ), '{', '}');
								if (!block.isEmpty() )
								{
									strins(const_cast<char*>(brace.getPtr()+1), "\n  float bgfx_FragDepth = 0.0;\n");
								}
							}
						}
					}

					// Replace all instances of gl_FragDepth with bgfx_FragDepth.
					for (bx::StringView fragDepth = bx::findIdentifierMatch(temp, "gl_FragDepth")
						; !fragDepth.isEmpty()
						; fragDepth = bx::findIdentifierMatch(fragDepth.getPtr(), "gl_FragDepth")
						)
					{
						char* insert = const_cast<char*>(fragDepth.getPtr() );
						strins(insert, "bg");
						bx::memCopy(insert + 2, "fx", 2);
					}
				}
				else if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL)
					 &&  BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL <= 21) )
				{
					const bool usesTextureLod = true
						&& s_extension[Extension::ARB_shader_texture_lod].m_supported
						&& !bx::findIdentifierMatch(code, s_ARB_shader_texture_lod).isEmpty()
						;

					const bool usesVertexID = true
						&& !s_extension[Extension::EXT_gpu_shader4].m_supported
						&& !bx::findIdentifierMatch(code, "gl_VertexID").isEmpty()
						;

					const bool usesInstanceID = true
						&& !s_extension[Extension::EXT_gpu_shader4].m_supported
						&& !bx::findIdentifierMatch(code, "gl_InstanceID").isEmpty()
						;

					const bool usesGpuShader4 = true
						&& s_extension[Extension::EXT_gpu_shader4].m_supported
						&& !bx::findIdentifierMatch(code, s_EXT_gpu_shader4).isEmpty()
						;

					// GpuShader5 extension is not supported on the fragment shader!
					const bool usesGpuShader5 = true
						&& m_type != GL_FRAGMENT_SHADER
						&& !bx::findIdentifierMatch(code, s_ARB_gpu_shader5).isEmpty()
						;

					const bool usesViewportLayerArray = true
						&& s_extension[Extension::ARB_shader_viewport_layer_array].m_supported
						&& !bx::findIdentifierMatch(code, s_ARB_shader_viewport_layer_array).isEmpty()
						;

					const bool usesIUsamplers   = !bx::findIdentifierMatch(code, s_uisamplers).isEmpty();
					const bool usesUint         = !bx::findIdentifierMatch(code, s_uint).isEmpty();
					const bool usesTexelFetch   = !bx::findIdentifierMatch(code, s_texelFetch).isEmpty();
					const bool usesTextureArray = !bx::findIdentifierMatch(code, s_textureArray).isEmpty();
					const bool usesTexture3D    = !bx::findIdentifierMatch(code, s_texture3D).isEmpty();
					const bool usesTextureMS    = !bx::findIdentifierMatch(code, s_ARB_texture_multisample).isEmpty();
					const bool usesPacking      = !bx::findIdentifierMatch(code, s_ARB_shading_language_packing).isEmpty();
					const bool usesInterpQ      = !bx::findIdentifierMatch(code, s_intepolationQualifier).isEmpty();

					uint32_t version = false
						|| usesTextureArray
						|| usesTexture3D
						|| usesIUsamplers
						|| usesVertexID
						|| usesUint
						|| usesTexelFetch
					    || usesGpuShader4
						|| usesGpuShader5
						|| usesInterpQ
						? 130
						: 120
						;

					version = 0 == bx::strCmp(code, "#version 430", 12) ? 430 : version;

					bx::write(&writer, &err, "#version %d\n", version);

					if (430 > version && usesTextureLod)
					{
						if (m_type == GL_FRAGMENT_SHADER)
						{
							bx::write(&writer
								, "#extension GL_ARB_shader_texture_lod : enable\n"
								  "#define texture2DGrad     texture2DGradARB\n"
								  "#define texture2DProjGrad texture2DProjGradARB\n"
								  "#define textureCubeGrad   textureCubeGradARB\n"
								, &err
								);
						}
					}

					if (usesInstanceID)
					{
						bx::write(&writer, "#extension GL_ARB_draw_instanced : enable\n", &err);
					}

					if (usesGpuShader4)
					{
						bx::write(&writer, "#extension GL_EXT_gpu_shader4 : enable\n", &err);
					}

					if (usesGpuShader5)
					{
						bx::write(&writer, "#extension GL_ARB_gpu_shader5 : enable\n", &err);
					}

					if (usesViewportLayerArray)
					{
						bx::write(&writer, "#extension GL_ARB_shader_viewport_layer_array : enable\n", &err);
					}

					if (usesPacking)
					{
						bx::write(&writer, "#extension GL_ARB_shading_language_packing : enable\n", &err);
					}

					if (usesTextureMS)
					{
						bx::write(&writer, "#extension GL_ARB_texture_multisample : enable\n", &err);
					}

					if (usesTextureArray)
					{
						bx::write(&writer, "#extension GL_EXT_texture_array : enable\n", &err);
						bx::write(&writer, "#define texture2DArrayLodEXT texture2DArrayLod\n", &err);
						bx::write(&writer, "#define textureArray texture\n", &err);
					}

					if (usesTexture3D)
					{
						bx::write(&writer, "#define texture3DEXT texture3D\n", &err);
						bx::write(&writer, "#define texture3DLodEXT texture3DLod\n", &err);
					}

					if (130 <= version)
					{
						if (430 > version)
						{
							if (m_type == GL_FRAGMENT_SHADER)
							{
								bx::write(&writer, "#define varying in\n", &err);
							}
							else
							{
								bx::write(&writer, "#define attribute in\n", &err);
								bx::write(&writer, "#define varying out\n", &err);
							}
						}

						uint32_t fragData = 0;

						if (!bx::findIdentifierMatch(code, "gl_FragData").isEmpty() )
						{
							for (uint32_t ii = 0, num = g_caps.limits.maxFBAttachments; ii < num; ++ii)
							{
								char tmpFragData[16];
								bx::snprintf(tmpFragData, BX_COUNTOF(tmpFragData), "gl_FragData[%d]", ii);
								fragData = bx::max(fragData, bx::strFind(code, tmpFragData).isEmpty() ? 0 : ii+1);
							}

							BGFX_FATAL(0 != fragData, Fatal::InvalidShader, "Unable to find and patch gl_FragData!");
						}

						if (0 != fragData)
						{
							bx::write(&writer, &err, "out vec4 bgfx_FragData[%d];\n", fragData);
							bx::write(&writer, "#define gl_FragData bgfx_FragData\n", &err);
						}
						else if (!bx::findIdentifierMatch(code, "gl_FragColor").isEmpty() )
						{
							bx::write(&writer
								, "out vec4 bgfx_FragColor;\n"
								  "#define gl_FragColor bgfx_FragColor\n"
								, &err
								);
						}
					}
					else
					{
						if (m_type == GL_FRAGMENT_SHADER)
						{
							bx::write(&writer, "#define in varying\n", &err);
						}
						else
						{
							bx::write(&writer
								, "#define in attribute\n"
								  "#define out varying\n"
								, &err
								);
						}
					}

					bx::write(&writer
						, "#define lowp\n"
						  "#define mediump\n"
						  "#define highp\n"
						, &err
						);

					if (!usesInterpQ)
					{
						bx::write(&writer
							,
							  "#define centroid\n"
							  "#define flat\n"
							  "#define noperspective\n"
							  "#define smooth\n"
							, &err
							);
					}

					if (version == 430)
					{
						int32_t verLen = bx::strLen("#version 430\n");
						bx::write(&writer, code.getPtr()+verLen, code.getLength()-verLen, &err);
					}
					else
					{
						bx::write(&writer, code, &err);
					}

					bx::write(&writer, '\0', &err);
				}
				else if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL   >= 31)
					 ||  s_renderGL->m_gles3)
				{
					if (s_renderGL->m_gles3)
					{
						bx::write(&writer, &err
							, "#version 300 es\n"
							  "precision %s float;\n"
							, m_type == GL_FRAGMENT_SHADER ? "mediump" : "highp"
							);
					}
					else if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL >= 32) )
					{
						// RenderDoc replay needs a GLSL version with profile support.
						bx::write(&writer, "#version 150\n", &err);
					}
					else
					{
						bx::write(&writer, "#version 140\n", &err);
					}

					bx::write(&writer
						, "#define texture2DLod    textureLod\n"
						  "#define texture3DLod    textureLod\n"
						  "#define textureCubeLod  textureLod\n"
						  "#define texture2DGrad   textureGrad\n"
						  "#define texture3DGrad   textureGrad\n"
						  "#define textureCubeGrad textureGrad\n"
						, &err
						);

					if (m_type == GL_FRAGMENT_SHADER)
					{
						bx::write(&writer
							, "#define varying        in\n"
							  "#define texture2D      texture\n"
							  "#define texture2DArray texture\n"
							  "#define texture2DProj  textureProj\n"
							, &err
							);

						if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) )
						{
							bx::write(&writer
								, "#define shadow2D(_sampler, _coord) vec2(textureProj(_sampler, vec4(_coord, 1.0) ) )\n"
								  "#define shadow2DProj(_sampler, _coord) vec2(textureProj(_sampler, _coord) )\n"
								, &err
								);
						}
						else
						{
							bx::write(&writer
								, "#define shadow2D(_sampler, _coord) (textureProj(_sampler, vec4(_coord, 1.0) ) )\n"
								  "#define shadow2DProj(_sampler, _coord) (textureProj(_sampler, _coord) )\n"
								, &err
								);
						}

						bx::write(&writer
							, "#define texture3D   texture\n"
							  "#define textureCube texture\n"
							, &err
							);

						uint32_t fragData = 0;

						bool patchedFragData = s_renderGL->m_gles3 && !bx::findIdentifierMatch(code, "bgfx_FragData").isEmpty();

						if (!patchedFragData && !bx::findIdentifierMatch(code, "gl_FragData").isEmpty() )
						{
							for (uint32_t ii = 0, num = g_caps.limits.maxFBAttachments; ii < num; ++ii)
							{
								char tmpFragData[16];
								bx::snprintf(tmpFragData, BX_COUNTOF(tmpFragData), "gl_FragData[%d]", ii);
								fragData = bx::max(fragData, bx::strFind(code, tmpFragData).isEmpty() ? 0 : ii+1);
							}

							BGFX_FATAL(0 != fragData, Fatal::InvalidShader, "Unable to find and patch gl_FragData!");
						}

						if (!bx::findIdentifierMatch(code, "beginFragmentShaderOrdering").isEmpty() )
						{
							if (s_extension[Extension::INTEL_fragment_shader_ordering].m_supported)
							{
								bx::write(&writer, "#extension GL_INTEL_fragment_shader_ordering : enable\n", &err);
							}
							else
							{
								bx::write(&writer, "#define beginFragmentShaderOrdering()\n", &err);
							}
						}

						if (!bx::findIdentifierMatch(code, s_ARB_texture_multisample).isEmpty() )
						{
							bx::write(&writer, "#extension GL_ARB_texture_multisample : enable\n", &err);
						}

						if (0 != fragData)
						{
							if (!patchedFragData)
							{
								bx::write(&writer, &err, "out vec4 bgfx_FragData[%d];\n", fragData);
								bx::write(&writer, "#define gl_FragData bgfx_FragData\n", &err);
							}
						}
						else if (!patchedFragData)
						{
							if (bx::findIdentifierMatch(code, "bgfx_FragColor").isEmpty() )
							{
								bx::write(&writer
									, "out vec4 bgfx_FragColor;\n"
									  "#define gl_FragColor bgfx_FragColor\n"
									, &err
									);
							}
						}
					}
					else
					{
						bx::write(&writer
							, "#define attribute in\n"
							  "#define varying   out\n"
							, &err
							);
					}

					if (!s_renderGL->m_gles3)
					{
						bx::write(&writer
							, "#define lowp\n"
							  "#define mediump\n"
							  "#define highp\n"
							, &err
							);
					}

					bx::write(&writer, code.getPtr(), code.getLength(), &err);
					bx::write(&writer, '\0', &err);
				}

				code.set(temp);
			}
			else if (GL_COMPUTE_SHADER == m_type)
			{
				int32_t codeLen = (int32_t)bx::strLen(code);
				int32_t tempLen = codeLen + (4<<10);
				char* temp = (char*)BX_STACK_ALLOC(tempLen);
				bx::StaticMemoryBlockWriter writer(temp, tempLen);

				int32_t verLen = 0;
				if (s_renderGL->m_gles3)
				{
					const char* str = "#version 310 es\n";
					verLen = bx::strLen(str);
					bx::write(&writer, &err, str);
				}
				else
				{
					const char* str = "#version 430\n";
					verLen = bx::strLen(str);
					bx::write(&writer, &err, str);
				}

				bx::write(&writer
					, "#define texture2DLod             textureLod\n"
					  "#define texture2DLodOffset       textureLodOffset\n"
					  "#define texture2DArrayLod        textureLod\n"
					  "#define texture2DArrayLodOffset  textureLodOffset\n"
					  "#define texture3DLod             textureLod\n"
					  "#define textureCubeLod           textureLod\n"
					  "#define texture2DGrad            textureGrad\n"
					  "#define texture3DGrad            textureGrad\n"
					  "#define textureCubeGrad          textureGrad\n"
					, &err
					);

				bx::write(&writer, code.getPtr()+verLen, codeLen-verLen, &err);
				bx::write(&writer, '\0', &err);

				code = temp;
			}

			{
				const int32_t constTempLen = code.getLength() + 128;
				char* constTemp = (char*)BX_STACK_ALLOC(constTempLen);
				code = patchNdcConstant(code, constTemp, constTempLen);

#if BGFX_CONFIG_GL_NORMALIZE_NDC_CONVENTIONS
				char* ndcTemp = NULL;
				if (GL_VERTEX_SHADER   == m_type
				||  GL_FRAGMENT_SHADER == m_type)
				{
					const int32_t ndcTempLen = code.getLength() + (4<<10);
					ndcTemp = (char*)BX_STACK_ALLOC(ndcTempLen);
					code = patchNdcConventions(code, m_type, ndcTemp, ndcTempLen);
				}
#endif // BGFX_CONFIG_GL_NORMALIZE_NDC_CONVENTIONS

				const GLchar* str = (const GLchar*)code.getPtr();
				int32_t len = code.getLength();
				GL_CHECK(glShaderSource(m_id, 1, &str, &len) );
			}

			GL_CHECK(glCompileShader(m_id) );

			GLint compiled = 0;
			GL_CHECK(glGetShaderiv(m_id, GL_COMPILE_STATUS, &compiled) );

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (!allowEglGlCall())
			{
				return;
			}
#endif
			if (0 == compiled)
			{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				reportEglShaderStatus("glGetShaderiv(GL_COMPILE_STATUS)", GL_COMPILE_STATUS, m_id
					, eglShaderStage(m_type), glGetShaderInfoLog);
#else
				bx::LineReader lineReader(code);
				for (int32_t line = 1; !lineReader.isDone(); ++line)
				{
					bx::StringView str = lineReader.next();
					BX_TRACE("%3d %.*s", line, str.getLength(), str.getPtr() );
					BX_UNUSED(str, line);
				}

				GLsizei len;
				char log[1024];
				GL_CHECK(glGetShaderInfoLog(m_id, sizeof(log), &len, log) );

				GL_CHECK(glDeleteShader(m_id) );
				m_id = 0;
				BGFX_FATAL(false, bgfx::Fatal::InvalidShader, "Failed to compile shader. %d: %s", compiled, log);
#endif
			}
			else if (BX_ENABLED(BGFX_CONFIG_DEBUG)
				 &&  s_extension[Extension::ANGLE_translated_shader_source].m_supported
				 &&  NULL != glGetTranslatedShaderSourceANGLE)
			{
				GLsizei len;
				GL_CHECK(glGetShaderiv(m_id, GL_TRANSLATED_SHADER_SOURCE_LENGTH_ANGLE, &len) );

				char* source = (char*)BX_STACK_ALLOC(len);
				GL_CHECK(glGetTranslatedShaderSourceANGLE(m_id, len, &len, source) );

				BX_TRACE("ANGLE source (len: %d):\n%s\n####", len, source);
			}
		}
	}

	void ShaderGL::destroy()
	{
		if (0 != m_id)
		{
			GL_CHECK(glDeleteShader(m_id) );
			m_id = 0;
		}
	}

	void FrameBufferGL::create(uint8_t _num, const Attachment* _attachment)
	{
		GL_CHECK(glGenFramebuffers(1, &m_fbo[0]) );

		m_denseIdx = UINT16_MAX;
		m_numTh = _num;
		bx::memCopy(m_attachment, _attachment, _num*sizeof(Attachment) );

		m_needPresent = false;

		postReset();
	}

	void FrameBufferGL::postReset()
	{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		if (!allowEglGlCall() )
		{
			return;
		}
#endif
		if (0 != m_fbo[0])
		{
			GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_fbo[0]) );

			bool needResolve = false;

			GLenum buffers[BGFX_CONFIG_MAX_FRAME_BUFFER_ATTACHMENTS];

			uint32_t colorIdx = 0;
			for (uint32_t ii = 0; ii < m_numTh; ++ii)
			{
				const Attachment& at = m_attachment[ii];

				if (isValid(at.handle) )
				{
					TextureGL& texture = s_renderGL->m_textures[at.handle.idx];

					if (0 == colorIdx)
					{
						m_width  = bx::max(texture.m_width  >> at.mip, 1);
						m_height = bx::max(texture.m_height >> at.mip, 1);
					}

					GLenum attachment = GL_COLOR_ATTACHMENT0 + colorIdx;
					bimg::TextureFormat::Enum format = bimg::TextureFormat::Enum(texture.m_textureFormat);
					if (bimg::isDepth(format) )
					{
						const bimg::ImageBlockInfo& info = bimg::getBlockInfo(format);
						if (0 < info.stencilBits)
						{
							attachment = GL_DEPTH_STENCIL_ATTACHMENT;
						}
						else if (0 == info.depthBits)
						{
							attachment = GL_STENCIL_ATTACHMENT;
						}
						else
						{
							attachment = GL_DEPTH_ATTACHMENT;
						}
					}
					else if (Access::Write == at.access)
					{
						buffers[colorIdx] = attachment;
						++colorIdx;
					}

					if (0 != texture.m_rbo)
					{
						if (!(BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL >= 30) || s_renderGL->m_gles3)
							&& GL_DEPTH_STENCIL_ATTACHMENT == attachment)
						{
							GL_CHECK(glFramebufferRenderbuffer(GL_FRAMEBUFFER
								, GL_DEPTH_ATTACHMENT
								, GL_RENDERBUFFER
								, texture.m_rbo
								) );
							GL_CHECK(glFramebufferRenderbuffer(GL_FRAMEBUFFER
								, GL_STENCIL_ATTACHMENT
								, GL_RENDERBUFFER
								, texture.m_rbo
								) );
						}
						else
						{
							GL_CHECK(glFramebufferRenderbuffer(GL_FRAMEBUFFER
								, attachment
								, GL_RENDERBUFFER
								, texture.m_rbo
								) );
						}
					}
					else
					{
						const bool cubeArray = GL_TEXTURE_CUBE_MAP_ARRAY == texture.m_target;

						if ( (1 < texture.m_numLayers && !texture.isCubeMap() )
						||   cubeArray)
						{
							if (1 < at.numLayers)
							{
								const GLuint viewId = texture.getViewId(uint8_t(at.mip), 1, at.layer, at.numLayers);

								BX_ASSERT(0 == at.layer || viewId != texture.m_id
									, "Can't use start layer > 0 when binding multiple layers to a framebuffer."
									);

								GL_CHECK(glFramebufferTexture(GL_FRAMEBUFFER
									, attachment
									, viewId
									, viewId == texture.m_id ? at.mip : 0
									) );
							}
							else
							{
								GL_CHECK(glFramebufferTextureLayer(GL_FRAMEBUFFER
									, attachment
									, texture.m_id
									, at.mip
									, at.layer
									) );
							}
						}
						else
						{
							GLenum target = texture.isCubeMap()
								? GL_TEXTURE_CUBE_MAP_POSITIVE_X + at.layer
								: texture.m_target
								;

							GL_CHECK(glFramebufferTexture2D(GL_FRAMEBUFFER
								, attachment
								, target
								, texture.m_id
								, at.mip
								) );
						}
					}

					needResolve |= (0 != texture.m_rbo) && (0 != texture.m_id);
				}
			}

			m_num = uint8_t(colorIdx);

			if (0 == colorIdx && BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) )
			{
				// When only depth is attached disable draw buffer to avoid
				// GL_FRAMEBUFFER_INCOMPLETE_DRAW_BUFFER.
				GL_CHECK(glDrawBuffer(GL_NONE) );
			}
			else if (g_caps.limits.maxFBAttachments > 1)
			{
				GL_CHECK(glDrawBuffers(colorIdx, buffers) );
			}

			if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) || s_renderGL->m_gles3)
			{
				// Disable read buffer to avoid GL_FRAMEBUFFER_INCOMPLETE_READ_BUFFER.
				GL_CHECK(glReadBuffer(GL_NONE) );
			}

			frameBufferValidate();

			if (needResolve)
			{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				if (0 == m_fbo[1])
#endif
				{
					GL_CHECK(glGenFramebuffers(1, &m_fbo[1]) );
				}
				GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_fbo[1]) );

				colorIdx = 0;
				for (uint32_t ii = 0; ii < m_numTh; ++ii)
				{
					const Attachment& at = m_attachment[ii];

					if (isValid(at.handle) )
					{
						const TextureGL& texture = s_renderGL->m_textures[at.handle.idx];

						if (0 != texture.m_rbo && 0 != texture.m_id)
						{

							GLenum attachment = GL_INVALID_ENUM;
							bimg::TextureFormat::Enum format = bimg::TextureFormat::Enum(texture.m_textureFormat);
							if (bimg::isDepth(format) )
							{
								const bimg::ImageBlockInfo& info = bimg::getBlockInfo(format);
								if (0 < info.stencilBits)
								{
									attachment = GL_DEPTH_STENCIL_ATTACHMENT;
								}
								else if (0 == info.depthBits)
								{
									attachment = GL_STENCIL_ATTACHMENT;
								}
								else
								{
									attachment = GL_DEPTH_ATTACHMENT;
								}
							}
							else
							{
								attachment = GL_COLOR_ATTACHMENT0 + colorIdx;
								++colorIdx;
							}

							GLenum target = texture.isCubeMap()
								? GL_TEXTURE_CUBE_MAP_POSITIVE_X + at.layer
								: texture.m_target
								;

							GL_CHECK(glFramebufferTexture2D(GL_FRAMEBUFFER
								, attachment
								, target
								, texture.m_id
								, at.mip
								) );
						}
					}
				}

				frameBufferValidate();
			}

			GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, s_renderGL->m_msaaBackBufferFbo) );
		}
	}

	void FrameBufferGL::create(uint16_t _denseIdx, void* _nwh, uint32_t _width, uint32_t _height)
	{
		m_swapChain = s_renderGL->m_glctx.createSwapChain(_nwh, _width, _height);
		m_width     = _width;
		m_height    = _height;
		m_numTh     = 0;
		m_denseIdx  = _denseIdx;
		m_needPresent = false;
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		m_eglFrameFailed = false;
		m_eglLastWindowFault = 0;
#endif
	}

	uint16_t FrameBufferGL::destroy()
	{
		if (0 != m_fbo[0])
		{
			GL_CHECK(glDeleteFramebuffers(0 == m_fbo[1] ? 1 : 2, m_fbo) );
			m_num = 0;
		}

		if (NULL != m_swapChain)
		{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			const int32_t result = s_renderGL->m_glctx.destroySwapChainStatus(m_swapChain);
			if (EGL_SUCCESS != result)
			{
				s_renderGL->deferMainEglContext(result, "window-destroy-restore-main");
			}
#else
			s_renderGL->m_glctx.destroySwapChain(m_swapChain);
#endif
			m_swapChain = NULL;
		}

		bx::memSet(m_fbo, 0, sizeof(m_fbo) );
		uint16_t denseIdx = m_denseIdx;
		m_denseIdx = UINT16_MAX;
		m_needPresent = false;
		m_numTh = 0;
#if BGFX_USE_WGL
		m_wglOutputFault = 0;
		m_wglFaultFrame = 0;
		m_wglWindowGeneration = 0;
		m_wglNativeWindow = 0;
		m_wglTracksClientExtent = false;
		m_width = 0;
		m_height = 0;
#endif
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		m_eglResourceFault = 0;
		m_eglWindowGeneration = 0;
		m_eglNativeWindow = 0;
		m_eglLastWindowFault = 0;
		m_eglLastPresentFault = 0;
		m_eglFrameFailed = false;
		m_eglDebugCallback = false;
#endif

		return denseIdx;
	}

	void FrameBufferGL::resolve()
	{
		if (0 != m_fbo[1])
		{
			uint32_t colorIdx = 0;
			for (uint32_t ii = 0; ii < m_numTh; ++ii)
			{
				const Attachment& at = m_attachment[ii];

				if (isValid(at.handle) )
				{
					const TextureGL& texture = s_renderGL->m_textures[at.handle.idx];

					const bool writeOnly = 0 != (texture.m_flags&BGFX_TEXTURE_RT_WRITE_ONLY);
					bimg::TextureFormat::Enum format = bimg::TextureFormat::Enum(texture.m_textureFormat);

					if (!bimg::isDepth(format) )
					{
						GL_CHECK(glDisable(GL_SCISSOR_TEST) );

						GL_CHECK(glBindFramebuffer(GL_READ_FRAMEBUFFER, m_fbo[0]) );
						GL_CHECK(glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_fbo[1]) );

						GL_CHECK(glReadBuffer(GL_COLOR_ATTACHMENT0 + colorIdx) );

						if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) )
						{
							GL_CHECK(glDrawBuffer(GL_COLOR_ATTACHMENT0 + colorIdx) );
						}
						else
						{
							const GLenum drawBuffer = GL_COLOR_ATTACHMENT0 + colorIdx;
							GL_CHECK(glDrawBuffers(1, &drawBuffer) );
						}

						colorIdx++;

						GL_CHECK(glBlitFramebuffer(0
							, 0
							, m_width
							, m_height
							, 0
							, 0
							, m_width
							, m_height
							, GL_COLOR_BUFFER_BIT
							, GL_NEAREST
							) );
					}
					else if (!writeOnly)
					{
						GL_CHECK(glDisable(GL_SCISSOR_TEST) );

						GL_CHECK(glBindFramebuffer(GL_READ_FRAMEBUFFER, m_fbo[0]) );
						GL_CHECK(glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_fbo[1]) );

						GL_CHECK(glBlitFramebuffer(0
							, 0
							, m_width
							, m_height
							, 0
							, 0
							, m_width
							, m_height
							, GL_DEPTH_BUFFER_BIT
							, GL_NEAREST
							) );
					}
				}
			}

			GL_CHECK(glBindFramebuffer(GL_READ_FRAMEBUFFER, m_fbo[0]) );

			if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) || s_renderGL->m_gles3)
			{
				GL_CHECK(glReadBuffer(GL_NONE) );
			}

			GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, s_renderGL->m_msaaBackBufferFbo) );
		}

		for (uint32_t ii = 0; ii < m_numTh; ++ii)
		{
			const Attachment& at = m_attachment[ii];

			if (isValid(at.handle) )
			{
				const TextureGL& texture = s_renderGL->m_textures[at.handle.idx];
				texture.resolve(at.resolve);
			}
		}
	}

	void FrameBufferGL::discard(uint16_t _flags)
	{
#if BGFX_USE_EGL
		if (NULL != m_swapChain)
		{
			GLenum attachments[3];
			GLsizei count = 0;
			if (0 != (_flags & BGFX_CLEAR_DISCARD_COLOR_0) )
			{
				attachments[count++] = GL_COLOR;
			}
			if (0 != (_flags & BGFX_CLEAR_DISCARD_DEPTH) )
			{
				attachments[count++] = GL_DEPTH;
			}
			if (0 != (_flags & BGFX_CLEAR_DISCARD_STENCIL) )
			{
				attachments[count++] = GL_STENCIL;
			}
			if (0 != count)
			{
				GL_CHECK(glInvalidateFramebuffer(GL_FRAMEBUFFER, count, attachments) );
			}
			return;
		}
#endif

		GLenum buffers[BGFX_CONFIG_MAX_FRAME_BUFFER_ATTACHMENTS+2];
		uint32_t idx = 0;

		if (BGFX_CLEAR_NONE != (_flags & BGFX_CLEAR_DISCARD_COLOR_MASK) )
		{
			for (uint32_t ii = 0, num = m_num; ii < num; ++ii)
			{
				if (BGFX_CLEAR_NONE != (_flags & (BGFX_CLEAR_DISCARD_COLOR_0<<ii) ) )
				{
					buffers[idx++] = GL_COLOR_ATTACHMENT0 + ii;
				}
			}
		}

		uint32_t dsFlags = _flags & (BGFX_CLEAR_DISCARD_DEPTH|BGFX_CLEAR_DISCARD_STENCIL);
		if (BGFX_CLEAR_NONE != dsFlags)
		{
			if (!BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGLES)
			&&  (BGFX_CLEAR_DISCARD_DEPTH|BGFX_CLEAR_DISCARD_STENCIL) == dsFlags)
			{
				buffers[idx++] = GL_DEPTH_STENCIL_ATTACHMENT;
			}
			else if (BGFX_CLEAR_DISCARD_DEPTH == dsFlags)
			{
				buffers[idx++] = GL_DEPTH_ATTACHMENT;
			}
			else if (BGFX_CLEAR_DISCARD_STENCIL == dsFlags)
			{
				buffers[idx++] = GL_STENCIL_ATTACHMENT;
			}
		}

		GL_CHECK(glInvalidateFramebuffer(GL_FRAMEBUFFER, idx, buffers) );
	}

	bool OcclusionQueryGL::create()
	{
		for (uint32_t ii = 0; ii < BX_COUNTOF(m_query); ++ii)
		{
			Query& query = m_query[ii];
			if (!GL_OPTIONAL_CHECK(QueryAllocation, glGenQueries(1, &query.m_id) ) )
			{
				destroy();
				return false;
			}
		}
		return true;
	}

	void OcclusionQueryGL::destroy()
	{
		for (uint32_t ii = 0; ii < BX_COUNTOF(m_query); ++ii)
		{
			Query& query = m_query[ii];
			if (0 != query.m_id)
			{
				GL_QUERY_CHECK(glDeleteQueries(1, &query.m_id) );
				query.m_id = 0;
			}
		}
	}

	bool OcclusionQueryGL::begin(Frame* _render, OcclusionQueryHandle _handle)
	{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		if (0 == m_control.reserve(1) )
		{
			resolve(_render);
			if (0 == m_control.reserve(1) )
			{
				fail(_render, _handle);
				return false;
			}
		}
#else
		while (0 == m_control.reserve(1) )
		{
			resolve(_render, true);
		}
#endif

		Query& query = m_query[m_control.m_current];
		query.m_handle = _handle;
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		query.m_generation = m_generation[_handle.idx];
#endif
		if (!GL_QUERY_CHECK(glBeginQuery(GL_SAMPLES_PASSED, query.m_id) ) )
		{
			fail(_render, _handle);
			m_control.m_write = m_control.m_current;
			return false;
		}
		return true;
	}

	void OcclusionQueryGL::end(Frame* _render)
	{
		if (!GL_QUERY_CHECK(glEndQuery(GL_SAMPLES_PASSED) ) )
		{
			// A rejected end may have left the current query active.
			GL_CHECK_I(glEndQuery(GL_SAMPLES_PASSED) );
			fail(_render, m_query[m_control.m_current].m_handle);
			m_control.m_write = m_control.m_current;
			return;
		}
		m_control.commit(1);
	}

	void OcclusionQueryGL::fail(Frame* _render, OcclusionQueryHandle _handle)
	{
		invalidate(_handle);
		m_unavailable[_handle.idx] = true;
		_render->m_occlusion[_handle.idx] = INT32_MIN;
	}

	void OcclusionQueryGL::resolve(Frame* _render, bool _wait)
	{
		while (0 != m_control.getNumUsed() )
		{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (!allowEglGlCall())
			{
				return;
			}
#endif
			Query& query = m_query[m_control.m_read];

			if (isValid(query.m_handle) )
			{
				const OcclusionQueryHandle handle = query.m_handle;
				const bool publishResult =
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
					query.m_generation == m_generation[handle.idx];
#else
					true;
#endif
				int32_t result = 0;

				if (!_wait)
				{
					if (!GL_QUERY_CHECK(glGetQueryObjectiv(query.m_id, GL_QUERY_RESULT_AVAILABLE, &result) ) )
					{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
						if (!allowEglGlCall())
						{
							return;
						}
#endif
						if (publishResult)
						{
							fail(_render, handle);
						}
						m_control.consume(1);
						continue;
					}
					if (!result)
					{
						break;
					}
				}

				if (publishResult)
				{
					if (GL_QUERY_CHECK(glGetQueryObjectiv(query.m_id, GL_QUERY_RESULT, &result) ) )
					{
						_render->m_occlusion[handle.idx] = result;
						m_unavailable[handle.idx] = false;
					}
					else
					{
						fail(_render, handle);
					}
				}
			}

			m_control.consume(1);
		}
	}

	void OcclusionQueryGL::invalidate(OcclusionQueryHandle _handle)
	{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		// Suppress publication while the old GL queries keep their slots until ready.
		++m_generation[_handle.idx];
#else
		const uint32_t size = m_control.m_size;

		for (uint32_t ii = 0, num = m_control.getNumUsed(); ii < num; ++ii)
		{
			Query& query = m_query[(m_control.m_read + ii) % size];
			if (query.m_handle.idx == _handle.idx)
			{
				query.m_handle.idx = bgfx::kInvalidHandle;
			}
		}
#endif
	}

	static bool isCompressedRegionCopyable(uint32_t _offset, uint32_t _extent, uint32_t _logical, uint32_t _blockDim)
	{
		return true
			&& 0 == _offset % _blockDim
			&& _offset + _extent <= _logical
			&& (0 == _extent % _blockDim || _offset + _extent == _logical)
			;
	}

	static bool blitCompressed2D(
		  const BlitItem& _bi
		, const TextureGL& _src
		, const TextureGL& _dst
		, bimg::TextureFormat::Enum _format
		)
	{
		if (GL_TEXTURE_2D != _src.m_target
		||  GL_TEXTURE_2D != _dst.m_target
		||  1 < _bi.m_depth
		||  GL_ZERO == _dst.m_internalFmt
		||  NULL == glGetCompressedTexImage)
		{
			return false;
		}

		const bimg::ImageBlockInfo& info = bimg::getBlockInfo(_format);

		const uint32_t blockW    = bx::max<uint32_t>(1, info.blockWidth);
		const uint32_t blockH    = bx::max<uint32_t>(1, info.blockHeight);
		const uint32_t blockSize = info.blockSize;

		if (0 != _bi.m_srcX % blockW
		||  0 != _bi.m_srcY % blockH
		||  0 != _bi.m_dstX % blockW
		||  0 != _bi.m_dstY % blockH)
		{
			return false;
		}

		const uint32_t srcMipW = bx::max<uint32_t>(1, _src.m_width  >> _bi.m_srcMip);
		const uint32_t srcMipH = bx::max<uint32_t>(1, _src.m_height >> _bi.m_srcMip);
		const uint32_t dstMipW = bx::max<uint32_t>(1, _dst.m_width  >> _bi.m_dstMip);
		const uint32_t dstMipH = bx::max<uint32_t>(1, _dst.m_height >> _bi.m_dstMip);

		const uint32_t copyW = bx::min<uint32_t>(_bi.m_width,  bx::min(srcMipW - _bi.m_srcX, dstMipW - _bi.m_dstX) );
		const uint32_t copyH = bx::min<uint32_t>(_bi.m_height, bx::min(srcMipH - _bi.m_srcY, dstMipH - _bi.m_dstY) );

		const uint32_t numBlocksX = (copyW + blockW - 1)/blockW;
		const uint32_t numBlocksY = (copyH + blockH - 1)/blockH;

		if (0 == numBlocksX
		||  0 == numBlocksY)
		{
			return false;
		}

		const uint32_t srcBlocksX = (srcMipW + blockW - 1)/blockW;
		const uint32_t srcBlocksY = (srcMipH + blockH - 1)/blockH;

		const uint32_t srcMipBytes = srcBlocksX*srcBlocksY*blockSize;
		const uint32_t numBytes   = numBlocksX*numBlocksY*blockSize;

		uint8_t* mip    = (uint8_t*)bx::alloc(g_allocator, srcMipBytes + numBytes);
		uint8_t* blocks = mip + srcMipBytes;

		GL_CHECK(glBindTexture(_src.m_target, _src.m_id) );
		GL_CHECK(glGetCompressedTexImage(_src.m_target, _bi.m_srcMip, mip) );
		GL_CHECK(glBindTexture(_src.m_target, 0) );

		const uint32_t rowBytes = numBlocksX*blockSize;

		for (uint32_t yy = 0; yy < numBlocksY; ++yy)
		{
			bx::memCopy(&blocks[yy*rowBytes]
				, &mip[( (_bi.m_srcY/blockH + yy)*srcBlocksX + _bi.m_srcX/blockW)*blockSize]
				, rowBytes
				);
		}

		const uint32_t uploadW = bx::min<uint32_t>(numBlocksX*blockW, dstMipW - _bi.m_dstX);
		const uint32_t uploadH = bx::min<uint32_t>(numBlocksY*blockH, dstMipH - _bi.m_dstY);

		GL_CHECK(glBindTexture(_dst.m_target, _dst.m_id) );
		GL_CHECK(glCompressedTexSubImage2D(_dst.m_target
			, _bi.m_dstMip
			, _bi.m_dstX
			, _bi.m_dstY
			, uploadW
			, uploadH
			, _dst.m_internalFmt
			, numBytes
			, blocks
			) );
		GL_CHECK(glBindTexture(_dst.m_target, 0) );

		bx::free(g_allocator, mip);

		return true;
	}

	void RendererContextGL::submitBlit(BlitState& _bs, uint16_t _view)
	{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		if (0 != m_eglFrameResourceFault || !_bs.hasItem(_view) )
		{
			return;
		}

		const SwapChainGL* chain = isValid(m_fbh) ? m_frameBuffers[m_fbh.idx].m_swapChain : NULL;
		struct BlitResult
		{
			RendererContextGL& renderer;
			EglGlFaultScope& scope;
			TextureGL& dst;
			const BlitItem& item;
			~BlitResult()
			{
				if (const uint32_t id = scope.finish(); 0 != id)
				{
					renderer.setEglTextureContentFault(dst, id);
				}
				else if (0 != dst.m_eglContentFault
				&& GL_TEXTURE_2D == dst.m_target && 1 == dst.m_numMips && 0 == item.m_dstMip
				&& 0 == item.m_dstX && 0 == item.m_dstY && 0 == item.m_dstZ
				&& item.m_width == dst.m_width && item.m_height == dst.m_height && 1 >= item.m_depth)
				{
					const uint32_t id = dst.m_eglContentFault;
					renderer.setEglTextureContentFault(dst, 0);
					bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=resume-blit-destination texture=%u frame=%u view=%u\n"
						, id, item.m_dst.idx, scope.m_frame, scope.m_view);
				}
			}
		};
#endif
		if (m_blitSupported)
		{
			while (_bs.hasItem(_view) )
			{
				const BlitItem& bi = _bs.advance();

				const TextureGL& src = m_textures[bi.m_src.idx];
				const TextureGL& dst = m_textures[bi.m_dst.idx];
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				EglGlFaultScope scope;
				scope.begin(m_glctx, "blit", m_eglFrameNum, _view, m_fbh.idx, chain, m_currentFbo, m_vao);
				if (const uint32_t pending = scope.m_fault; 0 != pending)
				{
					scope.finish();
					suppressEglFrameOutput(pending);
					return;
				}
				BlitResult result{*this, scope, m_textures[bi.m_dst.idx], bi};
				if (m_eglReplayFault && (pending(bi.m_src) || pending(bi.m_dst)))
				{
					scope.m_fault = m_eglReplayFault;
					continue;
				}
				if (const uint32_t fault = eglInvalidBlit(bi); 0 != fault)
				{
					scope.m_fault = fault;
					continue;
				}
#endif

				uint32_t width  = bi.m_width;
				uint32_t height = bi.m_height;

				const bimg::TextureFormat::Enum format = bimg::TextureFormat::Enum(src.m_textureFormat);

				if (bimg::isCompressed(format) )
				{
					const bimg::ImageBlockInfo& info = bimg::getBlockInfo(format);

					const uint32_t blockW = bx::max<uint32_t>(1, info.blockWidth);
					const uint32_t blockH = bx::max<uint32_t>(1, info.blockHeight);

					const uint32_t srcMipWidth  = bx::max<uint32_t>(1, src.m_width  >> bi.m_srcMip);
					const uint32_t srcMipHeight = bx::max<uint32_t>(1, src.m_height >> bi.m_srcMip);
					const uint32_t dstMipWidth  = bx::max<uint32_t>(1, dst.m_width  >> bi.m_dstMip);
					const uint32_t dstMipHeight = bx::max<uint32_t>(1, dst.m_height >> bi.m_dstMip);

					width  = bx::min(width,  bx::min(srcMipWidth  - bi.m_srcX, dstMipWidth  - bi.m_dstX) );
					height = bx::min(height, bx::min(srcMipHeight - bi.m_srcY, dstMipHeight - bi.m_dstY) );

					if ( (!isCompressedRegionCopyable(bi.m_srcX, width,  srcMipWidth,  blockW)
					||    !isCompressedRegionCopyable(bi.m_dstX, width,  dstMipWidth,  blockW)
					||    !isCompressedRegionCopyable(bi.m_srcY, height, srcMipHeight, blockH)
					||    !isCompressedRegionCopyable(bi.m_dstY, height, dstMipHeight, blockH) )
					&&   blitCompressed2D(bi, src, dst, format) )
					{
						continue;
					}
				}

				GL_CHECK(glCopyImageSubData(src.m_id
					, src.m_target
					, bi.m_srcMip
					, bi.m_srcX
					, bi.m_srcY
					, bi.m_srcZ
					, dst.m_id
					, dst.m_target
					, bi.m_dstMip
					, bi.m_dstX
					, bi.m_dstY
					, bi.m_dstZ
					, width
					, height
					, bx::max<int32_t>(bi.m_depth, 1)
					) );
			}
		}
		else if (m_blitFboSupported)
		{
			while (_bs.hasItem(_view) )
			{
				const BlitItem& bi = _bs.advance();

				const TextureGL& src = m_textures[bi.m_src.idx];
				const TextureGL& dst = m_textures[bi.m_dst.idx];
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				EglGlFaultScope scope;
				scope.begin(m_glctx, "blit", m_eglFrameNum, _view, m_fbh.idx, chain, m_currentFbo, m_vao);
				if (const uint32_t pending = scope.m_fault; 0 != pending)
				{
					scope.finish();
					suppressEglFrameOutput(pending);
					return;
				}
				BlitResult result{*this, scope, m_textures[bi.m_dst.idx], bi};
				if (m_eglReplayFault && (pending(bi.m_src) || pending(bi.m_dst)))
				{
					scope.m_fault = m_eglReplayFault;
					continue;
				}
				if (const uint32_t fault = eglInvalidBlit(bi); 0 != fault)
				{
					scope.m_fault = fault;
					continue;
				}
#endif

				BX_ASSERT(0 == bi.m_srcZ && 0 == bi.m_dstZ && 1 >= bi.m_depth
					, "Blitting 3D regions is not supported"
					);

				GLuint fbo = 0;
				GL_CHECK(glGenFramebuffers(1, &fbo) );

				GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, fbo) );

				GL_CHECK(glFramebufferTexture2D(GL_FRAMEBUFFER
					, GL_COLOR_ATTACHMENT0
					, GL_TEXTURE_2D
					, src.m_id
					, bi.m_srcMip
					) );

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				if (allowEglGlCall() )
				{
					const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
					checkEglGlCall(__FILE__, uint16_t(__LINE__), "glCheckFramebufferStatus");
					if (allowEglGlCall() && GL_FRAMEBUFFER_COMPLETE != status)
					{
						scope.fail(__FILE__, uint16_t(__LINE__), "glCheckFramebufferStatus", status, "framebuffer-status", true);
					}
				}
#else
				GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
				BX_ASSERT(GL_FRAMEBUFFER_COMPLETE == status, "glCheckFramebufferStatus failed 0x%08x", status);
				BX_UNUSED(status);
#endif

				GL_CHECK(glActiveTexture(GL_TEXTURE0) );
				GL_CHECK(glBindTexture(GL_TEXTURE_2D, dst.m_id) );

				GL_CHECK(glCopyTexSubImage2D(GL_TEXTURE_2D
					, bi.m_dstMip
					, bi.m_dstX
					, bi.m_dstY
					, bi.m_srcX
					, bi.m_srcY
					, bi.m_width
					, bi.m_height
					) );

				GL_CHECK(glDeleteFramebuffers(1, &fbo) );
				GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_currentFbo) );
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				if (!allowEglGlCall() )
				{
					GL_CHECK_I(glDeleteFramebuffers(1, &fbo) );
					GL_CHECK_I(glBindFramebuffer(GL_FRAMEBUFFER, m_currentFbo) );
				}
#endif
			}
		}

	}

	void RendererContextGL::submitUniformCache(UniformCacheState& _ucs, uint16_t _view)
	{
		while (_ucs.hasItem(_view) )
		{
			const UniformCacheItem& uci = _ucs.advance();

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (m_eglReplayFault && pending(UniformHandle{uci.m_handle})) continue;
#endif
			bx::memCopy(m_uniforms[uci.m_handle], &_ucs.m_frame->m_uniformCacheFrame.m_data[uci.m_offset], uci.m_size);
		}
	}

	void RendererContextGL::submit(Frame* _render, const ClearQuad& _clearQuad, const MipGen& /*_mipGen*/, TextVideoMemBlitter& _textVideoMemBlitter)
	{
#if BGFX_USE_WGL
		m_wglFrame = _render->m_frameNum;
		m_wglMainOutputFault = 0;
		m_wglView = UINT16_MAX;
#endif
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		m_eglFrameNum = _render->m_frameNum;
		m_eglMainOutputFault = 0;
		m_eglReplayFault = eglHasPendingResources() ? bx::max(1u, eglPendingResourceFault()) : 0;
		if (m_eglReplayFault) bx::memSet(m_eglReplayBlockedTarget, 0, sizeof(m_eglReplayBlockedTarget));
		s_eglQueryContext = &m_glctx;
		s_eglQueryFrame = m_eglFrameNum;
		{
			EglGlFaultScope entry;
			entry.begin(m_glctx, "submit-entry", m_eglFrameNum, UINT16_MAX, UINT16_MAX, NULL, m_currentFbo, m_vao);
			m_eglFrameResourceFault = entry.finish();
			if (0 == m_eglFrameResourceFault)
			{
				m_eglFrameResourceFault = m_eglPendingAnnotationFault;
			}
			m_eglPendingAnnotationFault = 0;
		}
		for (uint32_t ii = 1; ii < m_numWindows; ++ii)
		{
			FrameBufferGL& fb = m_frameBuffers[m_windows[ii].idx];
			fb.m_eglFrameFailed = false;
		}
		if (0 != m_eglFrameResourceFault)
		{
			suppressEglFrameOutput(m_eglFrameResourceFault);
			return;
		}
#endif
		if (_render->m_capture)
		{
			renderDocTriggerCapture();
		}

		if (!restoreDefaultContext() )
		{
			return;
		}

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		EglGlFaultScope setup;
		setup.begin(m_glctx, "submit-bindings", m_eglFrameNum, UINT16_MAX, UINT16_MAX, NULL, m_backBufferFbo, m_vao);
#else
		BGFX_GL_PROFILER_BEGIN_LITERAL("rendererSubmit", kColorView);
#endif

		if (0 != m_vao)
		{
			GL_CHECK(glBindVertexArray(m_vao) );
		}

		GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_backBufferFbo) );
		GL_CHECK(glFrontFace(GL_CW) );
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		if (const uint32_t id = setup.finish(); 0 != id)
		{
			suppressEglFrameOutput(id);
			return;
		}
		BGFX_GL_PROFILER_BEGIN_LITERAL("rendererSubmit", kColorView);
#endif

		updateResolution(_render->m_resolution);
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
		if (m_glctx.m_contextLost || 0 != m_eglFrameResourceFault)
		{
			return;
		}
#endif

		int64_t timeBegin = bx::getHPCounter();
		int64_t captureElapsed = 0;

		uint32_t frameQueryIdx = UINT32_MAX;

		if (m_timerQuerySupport)
		{
			frameQueryIdx = m_gpuTimer.begin(BGFX_CONFIG_MAX_VIEWS, _render->m_frameNum);
		}

		if (0 < _render->m_iboffset)
		{
			BGFX_PROFILER_SCOPE("bgfx/Update transient index buffer", kColorResource);
			TransientIndexBuffer* ib = _render->m_transientIb;
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (!m_eglReplayFault || !pending(ib->handle))
#endif
			m_indexBuffers[ib->handle.idx].update(0, _render->m_iboffset, ib->data, true);
		}

		if (0 < _render->m_vboffset)
		{
			BGFX_PROFILER_SCOPE("bgfx/Update transient vertex buffer", kColorResource);
			TransientVertexBuffer* vb = _render->m_transientVb;
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			if (!m_eglReplayFault || !pending(vb->handle))
#endif
			m_vertexBuffers[vb->handle.idx].update(0, _render->m_vboffset, vb->data, true);
		}

		_render->sort();

		RenderDraw currentState;
		currentState.clear();
		currentState.m_stateFlags = BGFX_STATE_NONE;
		currentState.m_stencil    = packStencil(BGFX_STENCIL_NONE, BGFX_STENCIL_NONE);

		RenderBind currentBind;
		currentBind.clear();

		static ViewState viewState;
		viewState.reset(_render);

		ProgramHandle currentProgram = BGFX_INVALID_HANDLE;
		ProgramHandle boundProgram   = BGFX_INVALID_HANDLE;
		SortKey key;
		uint16_t view = UINT16_MAX;
		FrameBufferHandle fbh = { BGFX_CONFIG_MAX_FRAME_BUFFERS };

		UniformCacheState ucs(_render);
		BlitState bs(_render);

		int32_t resolutionHeight = _render->m_resolution.height;
		uint32_t blendFactor = 0;

		uint8_t primIndex;
		{
			const uint64_t pt = 0;
			primIndex = uint8_t(pt>>BGFX_STATE_PT_SHIFT);
		}
		PrimInfo prim = s_primInfo[primIndex];

		GL_CHECK(glPolygonMode(GL_FRONT_AND_BACK
			, _render->m_debug&BGFX_DEBUG_WIREFRAME
			? GL_LINE
			: GL_FILL
			) );

		bool wasCompute = false;
		bool viewHasScissor = false;
		Rect viewScissorRect;
		viewScissorRect.clear();
		uint16_t discardFlags = BGFX_CLEAR_NONE;
		uint64_t ndcFrontCcw = 0;
		bool ndcFlipRectY = true;

		const bool blendIndependentSupported = s_extension[Extension::ARB_draw_buffers_blend].m_supported;
		const bool computeSupported = false
			|| (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) && s_extension[Extension::ARB_compute_shader].m_supported)
			||  BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGLES >= 31)
			;
		const uint32_t maxComputeBindings = g_caps.limits.maxComputeBindings;

		uint32_t statsNumPrimsSubmitted[BX_COUNTOF(s_primInfo)] = {};
		uint32_t statsNumPrimsRendered[BX_COUNTOF(s_primInfo)] = {};
		uint32_t statsNumInstances[BX_COUNTOF(s_primInfo)] = {};
		uint32_t statsNumIndices = 0;
		uint32_t statsKeyType[2] = {};

		Profiler<TimerQueryGL> profiler(
			  _render
			, m_gpuTimer
			, s_viewName
			, m_timerQuerySupport || BX_ENABLED(BGFX_USE_EGL && BX_PLATFORM_LINUX)
			);

		if (m_occlusionQuerySupport)
		{
			m_occlusionQuery.resolve(_render);
		}

		if (0 == (_render->m_debug&BGFX_DEBUG_IFH) )
		{
#if BGFX_USE_EGL
			m_currentFbo = m_msaaBackBufferFbo;
#endif
			GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_msaaBackBufferFbo) );

			viewState.m_rect = _render->m_view[0].m_rect;
			int32_t numItems = _render->m_numRenderItems;
			bool eglWindowView = false;
#if BGFX_USE_WGL
			bool skipWglView = false;
#endif
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			bool skipEglView = false;
#endif

			for (int32_t item = 0; item < numItems;)
			{
				const uint64_t encodedKey = _render->m_sortKeys[item];
				const bool isCompute = key.decode(encodedKey, _render->m_viewRemap);
				statsKeyType[isCompute]++;

				const bool viewChanged = 0
					|| key.m_view != view
					|| item == numItems
					;

				const uint32_t itemIdx       = _render->m_sortValues[item];
				const RenderItem& renderItem = _render->m_renderItem[itemIdx];
				const RenderBind& renderBind = _render->m_renderBind[isCompute ? renderItem.compute.m_bindIdx : renderItem.draw.m_bindIdx];
				++item;

				if (viewChanged)
				{
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
					finishEglView();
					m_eglView = key.m_view;
					m_eglViewWritesShared = false;
#endif
					view = key.m_view;
					currentProgram = BGFX_INVALID_HANDLE;

					if (item > 1)
					{
						profiler.end();
					}

					BGFX_GL_PROFILER_END();

#if BGFX_USE_WGL
					m_wglView = view;
					const FrameBufferHandle wglTarget = _render->m_view[view].m_fbh;
					skipWglView = isValid(wglTarget) && 0 != m_frameBuffers[wglTarget.idx].wglOutputFault(m_wglFrame);
#endif
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
					skipEglView = false;
					if (0 != m_eglFrameResourceFault)
					{
						BGFX_GL_PROFILER_BEGIN(view, kColorView);
						break;
					}
					const FrameBufferHandle target = _render->m_view[view].m_fbh;
					if (isValid(target) )
					{
						FrameBufferGL& frameBuffer = m_frameBuffers[target.idx];
						if (m_eglReplayFault)
						{
							bool blocked = pending(target) || m_eglReplayBlockedTarget[target.idx];
							if (!blocked)
							{
								for (uint8_t at = 0; at < frameBuffer.m_numTh; ++at)
									blocked |= pending(frameBuffer.m_attachment[at].handle);
								// Only the multi-target clear uses a shader, vertex buffer and layout.
								if (frameBuffer.m_num > 1 && (_render->m_view[view].m_clear.m_flags & BGFX_CLEAR_MASK))
								{
									blocked |= pending(_clearQuad.m_vb) || pending(_clearQuad.m_layout)
										|| pending(_clearQuad.m_program[frameBuffer.m_num-1])
										|| pending(m_clearQuadColor) || pending(m_clearQuadDepth);
								}
							}
							if (blocked)
							{
								m_eglReplayBlockedTarget[target.idx] = true;
								frameBuffer.m_needPresent = false;
								if (pending(target))
								{
									TextureHandle attachments[BGFX_CONFIG_MAX_FRAME_BUFFER_ATTACHMENTS];
									const uint8_t count = eglPendingFramebufferAttachments(target, attachments);
									for (uint8_t at = 0; at < count; ++at)
									{
										setEglTextureContentFault(m_textures[attachments[at].idx], m_eglReplayFault);
									}
								}
								else
								{
									setEglFramebufferContentFault(frameBuffer, m_eglReplayFault);
								}
							}
						}
						if (0 != frameBuffer.m_eglResourceFault || frameBuffer.m_eglFrameFailed
						|| (m_eglReplayFault && m_eglReplayBlockedTarget[target.idx]))
						{
							skipEglView = true;
							if (m_eglReplayFault) eglSkipWrites(renderBind, m_eglReplayFault);
							BGFX_GL_PROFILER_BEGIN(view, kColorView);
							if (!isCompute && 0 != (renderItem.draw.m_stateFlags & BGFX_STATE_INTERNAL_OCCLUSION_QUERY))
							{
								m_occlusionQuery.fail(_render, renderItem.draw.m_occlusionQuery);
							}
							continue;
						}
					}
#endif
					resolveFrameBuffer(_render->m_view[view].m_fbh);
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
					if (0 != m_eglFrameResourceFault)
					{
						BGFX_GL_PROFILER_BEGIN(view, kColorView);
						break;
					}
#endif
					submitUniformCache(ucs, view);
					submitBlit(bs, view);
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
					if (0 != m_eglFrameResourceFault)
					{
						BGFX_GL_PROFILER_BEGIN(view, kColorView);
						break;
					}
#endif

					if (_render->m_view[view].m_fbh.idx != fbh.idx
#if BGFX_USE_WGL
					&&  !skipWglView
#endif
					)
					{
						fbh = _render->m_view[view].m_fbh;
						resolutionHeight = _render->m_resolution.height;
						resolutionHeight = setFrameBuffer(fbh, resolutionHeight, discardFlags);
#if BGFX_USE_WGL
						if (!m_glctx.m_currentValid)
						{
							m_gpuTimer.cancel(frameQueryIdx);
							return;
						}
						skipWglView = 0 == resolutionHeight;
#endif
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
						if (0 != m_eglMainBindFault || m_glctx.m_contextLost)
						{
							return;
						}
						if (isValid(fbh) && m_frameBuffers[fbh.idx].m_eglFrameFailed)
						{
							skipEglView = true;
							BGFX_GL_PROFILER_BEGIN(view, kColorView);
							if (!isCompute && 0 != (renderItem.draw.m_stateFlags & BGFX_STATE_INTERNAL_OCCLUSION_QUERY))
							{
								m_occlusionQuery.fail(_render, renderItem.draw.m_occlusionQuery);
							}
							continue;
						}
#endif
					}

					setViewType(view, "  ");
					BGFX_GL_PROFILER_BEGIN(view, kColorView);

#if BGFX_USE_WGL
					if (skipWglView)
					{
						if (!isCompute && 0 != (renderItem.draw.m_stateFlags & BGFX_STATE_INTERNAL_OCCLUSION_QUERY))
						{
							m_occlusionQuery.fail(_render, renderItem.draw.m_occlusionQuery);
						}
						continue;
					}
#endif
					// The query pools belong to the main context.
					eglWindowView = BX_ENABLED(BGFX_USE_EGL || BGFX_USE_WGL)
						&& isValid(fbh)
						&& NULL != m_frameBuffers[fbh.idx].m_swapChain
						;
					bool profileGpuView = !eglWindowView;
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
					beginEglView(fbh);
					profileGpuView &= m_timerQuerySupport && allowEglGlCall();
#endif
					profiler.begin(view, profileGpuView, BX_ENABLED(BGFX_USE_EGL && BX_PLATFORM_LINUX) );

					viewState.m_rect = _render->m_view[view].m_rect;

					const bool offscreenFb = isValid(fbh)
						&& NULL == m_frameBuffers[fbh.idx].m_swapChain
						;
					viewState.m_ndcFixup = offscreenFb
						? -float(resolutionHeight)
						:  float(resolutionHeight)
						;
					ndcFrontCcw = offscreenFb && BX_ENABLED(BGFX_CONFIG_GL_NORMALIZE_NDC_CONVENTIONS)
						? BGFX_STATE_FRONT_CCW
						: 0
						;
					ndcFlipRectY = !(offscreenFb && BX_ENABLED(BGFX_CONFIG_GL_NORMALIZE_NDC_CONVENTIONS) );

					const Rect& clippedRect = _render->m_view[view].m_clippedRect;

					const Rect& scissorRect = _render->m_view[view].m_scissor;
					viewHasScissor  = !scissorRect.isZero();
					viewScissorRect = viewHasScissor ? scissorRect : clippedRect;

					GL_CHECK(glViewport(viewState.m_rect.m_x
						, ndcFlipRectY
							? resolutionHeight-viewState.m_rect.m_height-viewState.m_rect.m_y
							: viewState.m_rect.m_y
						, viewState.m_rect.m_width
						, viewState.m_rect.m_height
						) );

					Clear& clear = _render->m_view[view].m_clear;
					discardFlags = clear.m_flags & BGFX_CLEAR_DISCARD_MASK;
#if BGFX_USE_EGL
					m_fbDiscard = discardFlags;
#endif

					if (BGFX_CLEAR_NONE != (clear.m_flags & BGFX_CLEAR_MASK) )
					{
						clearQuad(_clearQuad, clippedRect, clear, resolutionHeight, _render->m_colorPalette);
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
						m_eglViewClearedColor = offscreenFb && 0 != (clear.m_flags & BGFX_CLEAR_COLOR)
							&& 0 == clippedRect.m_x && 0 == clippedRect.m_y
							&& clippedRect.m_width == m_frameBuffers[fbh.idx].m_width
							&& clippedRect.m_height == m_frameBuffers[fbh.idx].m_height;
#endif
					}

					GL_CHECK(glDisable(GL_STENCIL_TEST) );
					GL_CHECK(glEnable(GL_DEPTH_TEST) );
					GL_CHECK(glDepthFunc(GL_LESS) );
					GL_CHECK(glEnable(GL_CULL_FACE) );
					GL_CHECK(glDisable(GL_BLEND) );
				}

#if BGFX_USE_WGL
				if (skipWglView)
				{
					if (!isCompute && 0 != (renderItem.draw.m_stateFlags & BGFX_STATE_INTERNAL_OCCLUSION_QUERY))
					{
						m_occlusionQuery.fail(_render, renderItem.draw.m_occlusionQuery);
					}
					continue;
				}
#endif
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				if (skipEglView || !allowEglGlCall() )
				{
					const uint32_t skippedFault = m_eglViewFault.m_fault ? m_eglViewFault.m_fault : m_eglReplayFault;
					if (skippedFault) eglSkipWrites(renderBind, skippedFault);
					if ((skipEglView || eglWindowView) && !isCompute
					&& 0 != (renderItem.draw.m_stateFlags & BGFX_STATE_INTERNAL_OCCLUSION_QUERY))
					{
						m_occlusionQuery.fail(_render, renderItem.draw.m_occlusionQuery);
					}
					continue;
				}
				uint32_t replayFault = m_eglReplayFault && eglPendingItem(renderItem, isCompute, key.m_program, renderBind, _render)
					? m_eglReplayFault : 0;
				if (0 != m_eglUnavailablePrograms && isValid(key.m_program))
				{
					if (const uint32_t fault = m_program[key.m_program.idx].m_creationFault; 0 != fault)
					{
						if (m_eglViewDependencyTrace[view].shouldTrace(fault, m_eglFrameNum))
						{
							bgfx::trace(__FILE__, uint16_t(__LINE__)
								, "EGL GL fault #%u action=skip-program-dependent-item program=%u view=%u frame=%u window=%u\n"
								, fault, key.m_program.idx, view, m_eglFrameNum, m_fbh.idx);
						}
						eglSkipWrites(renderBind, fault);
						if (!isCompute && 0 != (renderItem.draw.m_stateFlags & BGFX_STATE_INTERNAL_OCCLUSION_QUERY))
						{
							m_occlusionQuery.fail(_render, renderItem.draw.m_occlusionQuery);
						}
						continue;
					}
				}
				if (!replayFault && m_eglInvalidBufferCount)
				{
					const EglBufferDependency dep = eglInvalidBuffers(renderItem, isCompute, renderBind);
					if (0 != dep.fault && dep.missing)
					{
						if (m_eglViewDependencyTrace[view].shouldTrace(dep.fault, m_eglFrameNum))
						{
							bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=skip-buffer-dependent-item view=%u frame=%u window=%u\n"
								, dep.fault, view, m_eglFrameNum, m_fbh.idx);
						}
						eglSkipWrites(renderBind, dep.fault);
						if (!isCompute && 0 != (renderItem.draw.m_stateFlags & BGFX_STATE_INTERNAL_OCCLUSION_QUERY))
						{
							m_occlusionQuery.fail(_render, renderItem.draw.m_occlusionQuery);
						}
						continue;
					}
					replayFault = dep.fault;
				}
				if (const uint32_t id = replayFault ? replayFault : eglInvalidInput(renderBind); 0 != id)
				{
					if (m_eglViewDependencyTrace[view].shouldTrace(id, m_eglFrameNum))
					{
						bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=skip-texture-dependent-output view=%u frame=%u\n"
							, id, view, m_eglFrameNum);
					}
					m_eglLastBindings = NULL;
					eglSkipWrites(renderBind, id);
					// This item never executed. Its declared writes are invalid, but earlier
					// successful writes in this view do not invalidate unrelated windows.
					m_eglViewWritesShared = false;
					if (!isCompute && 0 != (renderItem.draw.m_stateFlags & BGFX_STATE_INTERNAL_OCCLUSION_QUERY))
					{
						m_occlusionQuery.fail(_render, renderItem.draw.m_occlusionQuery);
					}
					m_eglViewFault.m_fault = id;
					continue;
				}
				m_eglLastBindings = &renderBind;
				m_eglViewWritesShared |= isCompute;
#endif

				if (isCompute)
				{
					if (!wasCompute)
					{
						wasCompute = true;

						setViewType(view, "C");
						BGFX_GL_PROFILER_END();
						BGFX_GL_PROFILER_BEGIN(view, kColorCompute);
					}

					if (computeSupported)
					{
						const RenderCompute& compute = renderItem.compute;

						ProgramGL& program = m_program[key.m_program.idx];
						setProgram(program.m_id);
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
						m_eglViewFault.m_itemSetup = true;
#endif

						GLbitfield barrier = 0;
						for (uint32_t ii = 0; ii < maxComputeBindings; ++ii)
						{
							const Binding& bind = renderBind.m_bind[ii];
							if (kInvalidHandle != bind.m_idx)
							{
								switch (bind.m_type)
								{
								case Binding::Texture:
									{
										TextureGL& texture = m_textures[bind.m_idx];
										texture.commit(ii, bind.m_samplerFlags, _render->m_colorPalette, bind.m_firstMip, bind.m_numMips, bind.m_firstLayer, bind.m_numLayers);
									}
									break;

								case Binding::Image:
									{
										TextureGL& texture = m_textures[bind.m_idx];

										GLuint    id      = texture.m_id;
										GLint     level   = bind.m_firstMip;
										GLint     layer   = bind.m_firstLayer;
										GLboolean layered = texture.isLayered() || UINT16_MAX != bind.m_numLayers ? GL_TRUE : GL_FALSE;

										if (UINT16_MAX != bind.m_numLayers
										&&  texture.isLayered() )
										{
											const GLuint viewId = texture.getViewId(bind.m_firstMip, 1, bind.m_firstLayer, bind.m_numLayers, NULL, true);

											if (viewId != texture.m_id)
											{
												id    = viewId;
												level = 0;
												layer = 0;
											}
										}

										GL_CHECK(glBindImageTexture(ii
											, id
											, level
											, layered
											, layer
											, s_access[bind.m_access]
											, s_imageFormat[bind.m_format])
											);
										barrier |= GL_SHADER_IMAGE_ACCESS_BARRIER_BIT;
										if (Access::Read != Access::Enum(bind.m_access) )
										{
											barrier |= GL_TEXTURE_FETCH_BARRIER_BIT;
										}
									}
									break;

								case Binding::IndexBuffer:
									{
										const IndexBufferGL& buffer = m_indexBuffers[bind.m_idx];
										GL_CHECK(glBindBufferBase(GL_SHADER_STORAGE_BUFFER, ii, buffer.m_id) );
										barrier |= GL_SHADER_STORAGE_BARRIER_BIT;
										if (Access::Read != Access::Enum(bind.m_access) )
										{
											barrier |= GL_COMMAND_BARRIER_BIT
												| GL_ELEMENT_ARRAY_BARRIER_BIT
												| GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT
												;
										}
									}
									break;

								case Binding::VertexBuffer:
									{
										const VertexBufferGL& buffer = m_vertexBuffers[bind.m_idx];
										GL_CHECK(glBindBufferBase(GL_SHADER_STORAGE_BUFFER, ii, buffer.m_id) );
										barrier |= GL_SHADER_STORAGE_BARRIER_BIT;
										if (Access::Read != Access::Enum(bind.m_access) )
										{
											barrier |= GL_COMMAND_BARRIER_BIT
												| GL_ELEMENT_ARRAY_BARRIER_BIT
												| GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT
												;
										}
									}
									break;
								}
							}
						}

						if (0 != barrier)
						{
							bool constantsChanged = compute.m_uniformBegin < compute.m_uniformEnd;
							rendererUpdateUniforms(this, _render->m_uniformBuffer[compute.m_uniformIdx], compute.m_uniformBegin, compute.m_uniformEnd);
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
							if (0 != m_eglRejectedUniformCount && allowEglGlCall())
							{
								if (const uint32_t fault = eglRejectedProgramUniform(key.m_program); 0 != fault)
								{
									rejectEglItemUniforms(compute, _render, fault);
									eglSkipWrites(renderBind, fault);
									if (m_eglViewDependencyTrace[view].shouldTrace(fault, m_eglFrameNum))
									{
										bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=skip-uniform-dependent-dispatch view=%u frame=%u window=%u\n"
											, fault, view, m_eglFrameNum, m_fbh.idx);
									}
									m_eglViewFault.m_itemSetup = false;
									continue;
								}
							}
#endif

							if (constantsChanged
							&&  NULL != program.m_constantBuffer)
							{
								commit(*program.m_constantBuffer);
							}

							viewState.setPredefined<1>(this, view, program, _render, compute);
						}

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
						m_eglViewFault.m_itemSetup = false;
						if (m_eglViewFault.m_rejectedSetup)
						{
							rejectEglItemSetup(compute, _render, renderBind, view, "dispatch");
							continue;
						}
#endif

						if (0 != barrier)
						{
							if (isValid(compute.m_indirectBuffer) )
							{
								barrier |= GL_COMMAND_BARRIER_BIT;
								const VertexBufferGL& vb = m_vertexBuffers[compute.m_indirectBuffer.idx];
								if (currentState.m_indirectBuffer.idx != compute.m_indirectBuffer.idx)
								{
									currentState.m_indirectBuffer = compute.m_indirectBuffer;
									GL_CHECK(glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, vb.m_id) );
								}

								uint32_t numDrawIndirect = UINT32_MAX == compute.m_numIndirect
									? vb.m_size/BGFX_CONFIG_DRAW_INDIRECT_STRIDE
									: compute.m_numIndirect
									;

								uintptr_t args = compute.m_startIndirect * BGFX_CONFIG_DRAW_INDIRECT_STRIDE;
								for (uint32_t ii = 0; ii < numDrawIndirect; ++ii)
								{
									GL_CHECK(glDispatchComputeIndirect( (GLintptr)args) );
									args += BGFX_CONFIG_DRAW_INDIRECT_STRIDE;
								}
							}
							else
							{
								if (isValid(currentState.m_indirectBuffer) )
								{
									currentState.m_indirectBuffer = BGFX_INVALID_HANDLE;
									GL_CHECK(glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0) );
								}

								GL_CHECK(glDispatchCompute(compute.m_numX, compute.m_numY, compute.m_numZ) );
							}

							GL_CHECK(glMemoryBarrier(barrier) );
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
							m_eglViewFault.m_acceptedItem |= allowEglGlCall();
#endif
						}
					}

					continue;
				}

				bool resetState = viewChanged || wasCompute;

				if (wasCompute)
				{
					wasCompute = false;

					setViewType(view, " ");
					BGFX_GL_PROFILER_END();
					BGFX_GL_PROFILER_BEGIN(view, kColorDraw);
				}

				const RenderDraw& draw = renderItem.draw;

				const bool hasOcclusionQuery = 0 != (draw.m_stateFlags & BGFX_STATE_INTERNAL_OCCLUSION_QUERY);
				if (hasOcclusionQuery && eglWindowView)
				{
					m_occlusionQuery.fail(_render, draw.m_occlusionQuery);
				}

				{
					const bool occluded = !eglWindowView
						&& isValid(draw.m_occlusionQuery)
						&& !hasOcclusionQuery
						&& !isVisible(_render, draw.m_occlusionQuery, 0 != (draw.m_submitFlags&BGFX_SUBMIT_INTERNAL_OCCLUSION_VISIBLE) )
						;

					if (occluded
					||  _render->m_frameCache.isZeroArea(viewScissorRect, draw.m_scissor) )
					{
						if (resetState)
						{
							currentState.clear();
							currentState.m_scissor = !draw.m_scissor;
							currentBind.clear();
						}

						continue;
					}
				}

				const uint64_t newFlags = draw.m_stateFlags ^ ndcFrontCcw;
				uint64_t changedFlags = currentState.m_stateFlags ^ newFlags;
				currentState.m_stateFlags = newFlags;

				const uint64_t newStencil = draw.m_stencil;
				uint64_t changedStencil = currentState.m_stencil ^ draw.m_stencil;
				currentState.m_stencil = newStencil;

				if (resetState)
				{
					currentState.clear();
					currentState.m_scissor = !draw.m_scissor;
					changedFlags   = BGFX_STATE_MASK;
					changedStencil = packStencil(BGFX_STENCIL_MASK, BGFX_STENCIL_MASK);
					currentState.m_stateFlags = newFlags;
					currentState.m_stencil    = newStencil;

					currentBind.clear();
				}

				uint16_t scissor = draw.m_scissor;
				if (currentState.m_scissor != scissor)
				{
					currentState.m_scissor = scissor;

					if (UINT16_MAX == scissor)
					{
						if (viewHasScissor)
						{
							GL_CHECK(glEnable(GL_SCISSOR_TEST) );
							GL_CHECK(glScissor(viewScissorRect.m_x
								, ndcFlipRectY
									? resolutionHeight-viewScissorRect.m_height-viewScissorRect.m_y
									: viewScissorRect.m_y
								, viewScissorRect.m_width
								, viewScissorRect.m_height
								) );
						}
						else
						{
							GL_CHECK(glDisable(GL_SCISSOR_TEST) );
						}
					}
					else
					{
						Rect scissorRect;
						scissorRect.setIntersect(viewScissorRect, _render->m_frameCache.m_rectCache.m_cache[scissor]);

						GL_CHECK(glEnable(GL_SCISSOR_TEST) );
						GL_CHECK(glScissor(scissorRect.m_x
							, ndcFlipRectY
								? resolutionHeight-scissorRect.m_height-scissorRect.m_y
								: scissorRect.m_y
							, scissorRect.m_width
							, scissorRect.m_height
							) );
					}
				}

				if (0 != changedStencil)
				{
					if (stencilEnabled(newStencil) )
					{
						GL_CHECK(glEnable(GL_STENCIL_TEST) );

						const uint32_t frmaskChanged = unpackStencil(0, changedStencil) & BGFX_STENCIL_FUNC_RMASK_MASK;
						const GLint    readMask      = (unpackStencil(0, newStencil)&BGFX_STENCIL_FUNC_RMASK_MASK)>>BGFX_STENCIL_FUNC_RMASK_SHIFT;

						uint8_t frontAndBack = stencilFrontAndBack(newStencil);

						if (0 != (changedStencil & (uint64_t(BGFX_STENCIL_FUNC_RMASK_MASK)<<32) ) )
						{
							GL_CHECK(glStencilMask(unpackStencilWriteMask(newStencil) ) );
						}

						for (uint8_t ii = 0, num = frontAndBack+1; ii < num; ++ii)
						{
							uint32_t stencil =  unpackStencil(ii, newStencil);
							uint32_t changed = (unpackStencil(ii, changedStencil) & ~BGFX_STENCIL_FUNC_RMASK_MASK) | frmaskChanged;
							GLenum      face = s_stencilFace[frontAndBack+ii];

							if ( (BGFX_STENCIL_TEST_MASK|BGFX_STENCIL_FUNC_REF_MASK|BGFX_STENCIL_FUNC_RMASK_MASK) & changed)
							{
								GLint    ref  = (stencil&BGFX_STENCIL_FUNC_REF_MASK)>>BGFX_STENCIL_FUNC_REF_SHIFT;
								uint32_t func = (stencil&BGFX_STENCIL_TEST_MASK    )>>BGFX_STENCIL_TEST_SHIFT;
								GL_CHECK(glStencilFuncSeparate(face, s_cmpFunc[func], ref, readMask) );
							}

							if ( (BGFX_STENCIL_OP_FAIL_S_MASK|BGFX_STENCIL_OP_FAIL_Z_MASK|BGFX_STENCIL_OP_PASS_Z_MASK) & changed)
							{
								uint32_t sfail = (stencil&BGFX_STENCIL_OP_FAIL_S_MASK)>>BGFX_STENCIL_OP_FAIL_S_SHIFT;
								uint32_t zfail = (stencil&BGFX_STENCIL_OP_FAIL_Z_MASK)>>BGFX_STENCIL_OP_FAIL_Z_SHIFT;
								uint32_t zpass = (stencil&BGFX_STENCIL_OP_PASS_Z_MASK)>>BGFX_STENCIL_OP_PASS_Z_SHIFT;
								GL_CHECK(glStencilOpSeparate(face, s_stencilOp[sfail], s_stencilOp[zfail], s_stencilOp[zpass]) );
							}
						}
					}
					else
					{
						GL_CHECK(glDisable(GL_STENCIL_TEST) );
					}
				}

				if ( ( (0
					 | BGFX_STATE_ALPHA_REF_MASK
					 | BGFX_STATE_BLEND_ALPHA_TO_COVERAGE
					 | BGFX_STATE_BLEND_EQUATION_MASK
					 | BGFX_STATE_BLEND_INDEPENDENT
					 | BGFX_STATE_BLEND_MASK
					 | BGFX_STATE_CONSERVATIVE_RASTER
					 | BGFX_STATE_CULL_MASK
					 | BGFX_STATE_FRONT_CCW
					 | BGFX_STATE_DEPTH_TEST_MASK
					 | BGFX_STATE_LINEAA
					 | BGFX_STATE_MSAA
					 | BGFX_STATE_POINT_SIZE_MASK
					 | BGFX_STATE_PT_MASK
					 | BGFX_STATE_WRITE_A
					 | BGFX_STATE_WRITE_RGB
					 | BGFX_STATE_WRITE_Z
					 ) & changedFlags)
				|| blendFactor != draw.m_rgba)
				{
					if (BGFX_STATE_FRONT_CCW & changedFlags)
					{
						GL_CHECK(glFrontFace( (BGFX_STATE_FRONT_CCW & newFlags) ? GL_CCW : GL_CW) );
					}

					if (BGFX_STATE_CULL_MASK & changedFlags)
					{
						if (BGFX_STATE_CULL_CCW & newFlags)
						{
							GL_CHECK(glEnable(GL_CULL_FACE) );
							GL_CHECK(glCullFace(GL_BACK) );
						}
						else if (BGFX_STATE_CULL_CW & newFlags)
						{
							GL_CHECK(glEnable(GL_CULL_FACE) );
							GL_CHECK(glCullFace(GL_FRONT) );
						}
						else
						{
							GL_CHECK(glDisable(GL_CULL_FACE) );
						}
					}

					if (BGFX_STATE_WRITE_Z & changedFlags)
					{
						GL_CHECK(glDepthMask(!!(BGFX_STATE_WRITE_Z & newFlags) ) );
					}

					if (BGFX_STATE_DEPTH_TEST_MASK & changedFlags)
					{
						uint32_t func = (newFlags&BGFX_STATE_DEPTH_TEST_MASK)>>BGFX_STATE_DEPTH_TEST_SHIFT;

						if (0 != func)
						{
							GL_CHECK(glEnable(GL_DEPTH_TEST) );
							GL_CHECK(glDepthFunc(s_cmpFunc[func]) );
						}
						else
						{
							if (BGFX_STATE_WRITE_Z & newFlags)
							{
								GL_CHECK(glEnable(GL_DEPTH_TEST) );
								GL_CHECK(glDepthFunc(GL_ALWAYS) );
							}
							else
							{
								GL_CHECK(glDisable(GL_DEPTH_TEST) );
							}
						}
					}

					if (BGFX_STATE_ALPHA_REF_MASK & changedFlags)
					{
						uint32_t ref = (newFlags&BGFX_STATE_ALPHA_REF_MASK)>>BGFX_STATE_ALPHA_REF_SHIFT;
						viewState.m_alphaRef = ref/255.0f;
					}

					if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) )
					{
						if ( (BGFX_STATE_PT_POINTS|BGFX_STATE_POINT_SIZE_MASK) & changedFlags)
						{
							float pointSize = (float)(bx::max(1, (newFlags&BGFX_STATE_POINT_SIZE_MASK)>>BGFX_STATE_POINT_SIZE_SHIFT) );
							GL_CHECK(glPointSize(pointSize) );
						}

						if (BGFX_STATE_MSAA & changedFlags)
						{
							GL_CHECK(BGFX_STATE_MSAA & newFlags
								? glEnable(GL_MULTISAMPLE)
								: glDisable(GL_MULTISAMPLE)
								);
						}

						if (BGFX_STATE_LINEAA & changedFlags)
						{
							GL_CHECK(BGFX_STATE_LINEAA & newFlags
								? glEnable(GL_LINE_SMOOTH)
								: glDisable(GL_LINE_SMOOTH)
								);
						}

						if (m_conservativeRasterSupport
						&&  BGFX_STATE_CONSERVATIVE_RASTER & changedFlags)
						{
							GL_CHECK(BGFX_STATE_CONSERVATIVE_RASTER & newFlags
								? glEnable(GL_CONSERVATIVE_RASTERIZATION_NV)
								: glDisable(GL_CONSERVATIVE_RASTERIZATION_NV)
								);
						}
					}

					if ( (BGFX_STATE_WRITE_A|BGFX_STATE_WRITE_RGB) & changedFlags)
					{
						const GLboolean rr = !!(newFlags&BGFX_STATE_WRITE_R);
						const GLboolean gg = !!(newFlags&BGFX_STATE_WRITE_G);
						const GLboolean bb = !!(newFlags&BGFX_STATE_WRITE_B);
						const GLboolean aa = !!(newFlags&BGFX_STATE_WRITE_A);
						GL_CHECK(glColorMask(rr, gg, bb, aa) );
					}

					if ( ( (0
						| BGFX_STATE_BLEND_ALPHA_TO_COVERAGE
						| BGFX_STATE_BLEND_EQUATION_MASK
						| BGFX_STATE_BLEND_INDEPENDENT
						| BGFX_STATE_BLEND_MASK
						) & changedFlags)
					||  blendFactor != draw.m_rgba)
					{
						if (m_atocSupport)
						{
							if (BGFX_STATE_BLEND_ALPHA_TO_COVERAGE & newFlags)
							{
								GL_CHECK(glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE) );
							}
							else
							{
								GL_CHECK(glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE) );
							}
						}

						if ( ( (0
							| BGFX_STATE_BLEND_EQUATION_MASK
							| BGFX_STATE_BLEND_INDEPENDENT
							| BGFX_STATE_BLEND_MASK
							) & newFlags)
						||  blendFactor != draw.m_rgba)
						{
							const bool enabled = !!(BGFX_STATE_BLEND_MASK & newFlags);
							const bool independent = !!(BGFX_STATE_BLEND_INDEPENDENT & newFlags)
								&& blendIndependentSupported
								;

							const uint32_t blend  = uint32_t( (newFlags&BGFX_STATE_BLEND_MASK)>>BGFX_STATE_BLEND_SHIFT);
							const uint32_t srcRGB = (blend    )&0xf;
							const uint32_t dstRGB = (blend>> 4)&0xf;
							const uint32_t srcA   = (blend>> 8)&0xf;
							const uint32_t dstA   = (blend>>12)&0xf;

							const uint32_t equ    = uint32_t( (newFlags&BGFX_STATE_BLEND_EQUATION_MASK)>>BGFX_STATE_BLEND_EQUATION_SHIFT);
							const uint32_t equRGB = (equ   )&0x7;
							const uint32_t equA   = (equ>>3)&0x7;

							const uint32_t numRt = getNumRt();

							if (!BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL)
							||  1 >= numRt
							||  !independent)
							{
								if (enabled)
								{
									GL_CHECK(glEnable(GL_BLEND) );
									GL_CHECK(glBlendFuncSeparate(s_blendFactor[srcRGB].m_src
										, s_blendFactor[dstRGB].m_dst
										, s_blendFactor[srcA].m_src
										, s_blendFactor[dstA].m_dst
										) );
									GL_CHECK(glBlendEquationSeparate(s_blendEquation[equRGB], s_blendEquation[equA]) );

									if ( (s_blendFactor[srcRGB].m_factor || s_blendFactor[dstRGB].m_factor)
									&&  blendFactor != draw.m_rgba)
									{
										const uint32_t rgba = draw.m_rgba;
										GLclampf rr = ( (rgba>>24)     )/255.0f;
										GLclampf gg = ( (rgba>>16)&0xff)/255.0f;
										GLclampf bb = ( (rgba>> 8)&0xff)/255.0f;
										GLclampf aa = ( (rgba    )&0xff)/255.0f;

										GL_CHECK(glBlendColor(rr, gg, bb, aa) );
									}
								}
								else
								{
									GL_CHECK(glDisable(GL_BLEND) );
								}
							}
							else
							{
								if (enabled)
								{
									GL_CHECK(glEnablei(GL_BLEND, 0) );
									GL_CHECK(glBlendFuncSeparatei(0
										, s_blendFactor[srcRGB].m_src
										, s_blendFactor[dstRGB].m_dst
										, s_blendFactor[srcA].m_src
										, s_blendFactor[dstA].m_dst
										) );
									GL_CHECK(glBlendEquationSeparatei(0
										, s_blendEquation[equRGB]
										, s_blendEquation[equA]
										) );
								}
								else
								{
									GL_CHECK(glDisablei(GL_BLEND, 0) );
								}

								for (uint32_t ii = 1, rgba = draw.m_rgba; ii < numRt; ++ii, rgba >>= 11)
								{
									if (0 != (rgba&0x7ff) )
									{
										const uint32_t src      = (rgba   )&0xf;
										const uint32_t dst      = (rgba>>4)&0xf;
										const uint32_t equation = (rgba>>8)&0x7;
										GL_CHECK(glEnablei(GL_BLEND, ii) );
										GL_CHECK(glBlendFunci(ii, s_blendFactor[src].m_src, s_blendFactor[dst].m_dst) );
										GL_CHECK(glBlendEquationi(ii, s_blendEquation[equation]) );
									}
									else
									{
										GL_CHECK(glDisablei(GL_BLEND, ii) );
									}
								}
							}
						}
						else
						{
							GL_CHECK(glDisable(GL_BLEND) );
						}

						blendFactor = draw.m_rgba;
					}

					const uint64_t pt = newFlags&BGFX_STATE_PT_MASK;
					primIndex = uint8_t(pt>>BGFX_STATE_PT_SHIFT);
					prim = s_primInfo[primIndex];
				}

				bool programChanged = false;
				bool constantsChanged = draw.m_uniformBegin < draw.m_uniformEnd;
				bool bindAttribs = false;
				rendererUpdateUniforms(this, _render->m_uniformBuffer[draw.m_uniformIdx], draw.m_uniformBegin, draw.m_uniformEnd);
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
				if (0 != m_eglRejectedUniformCount && isValid(key.m_program))
				{
					if (const uint32_t fault = eglRejectedProgramUniform(key.m_program); 0 != fault)
					{
						rejectEglItemUniforms(draw, _render, fault);
						eglSkipWrites(renderBind, fault);
						if (hasOcclusionQuery) m_occlusionQuery.fail(_render, draw.m_occlusionQuery);
						if (m_eglViewDependencyTrace[view].shouldTrace(fault, m_eglFrameNum))
						{
							bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=skip-uniform-dependent-draw view=%u frame=%u window=%u\n"
								, fault, view, m_eglFrameNum, m_fbh.idx);
						}
						continue;
					}
				}
#endif

				if (key.m_program.idx != currentProgram.idx)
				{
					currentProgram = key.m_program;
					GLuint id = isValid(currentProgram) ? m_program[currentProgram.idx].m_id : 0;

					// Skip rendering if program index is valid, but program is invalid.
					currentProgram = 0 == id ? ProgramHandle{kInvalidHandle} : currentProgram;

					setProgram(id);
					programChanged =
						constantsChanged =
						bindAttribs = true;
				}

				if (isValid(currentProgram) )
				{
					ProgramGL& program = m_program[currentProgram.idx];
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
					m_eglViewFault.m_itemSetup = true;
#endif

					if (constantsChanged
					&&  NULL != program.m_constantBuffer)
					{
						commit(*program.m_constantBuffer);
					}

					viewState.setPredefined<1>(this, view, program, _render, draw);

					{
						GLbitfield barrier = 0;
						for (uint32_t stage = 0; stage < BGFX_CONFIG_MAX_TEXTURE_SAMPLERS; ++stage)
						{
							const Binding& bind = renderBind.m_bind[stage];
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
							m_eglViewWritesShared |= kInvalidHandle != bind.m_idx
								&& Binding::Texture != bind.m_type
								&& Access::Read != Access::Enum(bind.m_access);
#endif
							Binding& current = currentBind.m_bind[stage];
							if (current.m_idx          != bind.m_idx
							||  current.m_type         != bind.m_type
							||  current.m_samplerFlags != bind.m_samplerFlags
							||  current.m_firstLayer   != bind.m_firstLayer
							||  current.m_numLayers    != bind.m_numLayers
							||  current.m_firstMip     != bind.m_firstMip
							||  current.m_numMips      != bind.m_numMips
							||  programChanged)
							{
								if (kInvalidHandle != bind.m_idx)
								{
									switch (bind.m_type)
									{
									case Binding::Image:
										{
											TextureGL& texture = m_textures[bind.m_idx];

											GLuint    id      = texture.m_id;
											GLint     level   = bind.m_firstMip;
											GLint     layer   = bind.m_firstLayer;
											GLboolean layered = texture.isLayered() || UINT16_MAX != bind.m_numLayers ? GL_TRUE : GL_FALSE;

											if (UINT16_MAX != bind.m_numLayers
											&&  texture.isLayered() )
											{
												const GLuint viewId = texture.getViewId(bind.m_firstMip, 1, bind.m_firstLayer, bind.m_numLayers, NULL, true);

												if (viewId != texture.m_id)
												{
													id    = viewId;
													level = 0;
													layer = 0;
												}
											}

											GL_CHECK(glBindImageTexture(stage
												, id
												, level
												, layered
												, layer
												, s_access[bind.m_access]
												, s_imageFormat[bind.m_format])
												);
											barrier |= GL_SHADER_IMAGE_ACCESS_BARRIER_BIT;
										}
										break;

									case Binding::Texture:
										{
											TextureGL& texture = m_textures[bind.m_idx];
											texture.commit(stage, bind.m_samplerFlags, _render->m_colorPalette, bind.m_firstMip, bind.m_numMips, bind.m_firstLayer, bind.m_numLayers);
										}
										break;

									case Binding::IndexBuffer:
										{
											const IndexBufferGL& buffer = m_indexBuffers[bind.m_idx];
											GL_CHECK(glBindBufferBase(GL_SHADER_STORAGE_BUFFER, stage, buffer.m_id) );
										}
										break;

									case Binding::VertexBuffer:
										{
											const VertexBufferGL& buffer = m_vertexBuffers[bind.m_idx];
											GL_CHECK(glBindBufferBase(GL_SHADER_STORAGE_BUFFER, stage, buffer.m_id) );
										}
										break;
									}
								}
							}

							current = bind;
						}

						if (0 != barrier)
						{
							GL_CHECK(glMemoryBarrier(barrier) );
						}
					}

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
					m_eglViewFault.m_itemSetup = false;
					if (m_eglViewFault.m_rejectedSetup)
					{
						rejectEglItemSetup(draw, _render, renderBind, view, "draw");
						currentProgram = BGFX_INVALID_HANDLE;
						currentBind.clear(BGFX_DISCARD_BINDINGS);
						if (hasOcclusionQuery)
						{
							m_occlusionQuery.fail(_render, draw.m_occlusionQuery);
						}
						continue;
					}
#endif

					{
						if (UINT32_MAX != draw.m_streamMask)
						{
							for (BitMaskToIndexIteratorT it(draw.m_streamMask); !it.isDone(); it.next() )
							{
								const uint8_t idx = it.idx;

								if (currentState.m_stream[idx].m_handle.idx != draw.m_stream[idx].m_handle.idx)
								{
									currentState.m_stream[idx].m_handle = draw.m_stream[idx].m_handle;
									bindAttribs = true;
								}

								if (currentState.m_stream[idx].m_startVertex != draw.m_stream[idx].m_startVertex)
								{
									currentState.m_stream[idx].m_startVertex = draw.m_stream[idx].m_startVertex;
									bindAttribs = true;
								}

								if (currentState.m_stream[idx].m_layoutHandle.idx != draw.m_stream[idx].m_layoutHandle.idx)
								{
									currentState.m_stream[idx].m_layoutHandle = draw.m_stream[idx].m_layoutHandle;
									bindAttribs = true;
								}
							}
						}

						if (programChanged
						||  currentState.m_streamMask             != draw.m_streamMask
						||  currentState.m_instanceDataBuffer.idx != draw.m_instanceDataBuffer.idx
						||  currentState.m_instanceDataOffset     != draw.m_instanceDataOffset
						||  currentState.m_instanceDataStride     != draw.m_instanceDataStride)
						{
							currentState.m_streamMask         = draw.m_streamMask;
							currentState.m_instanceDataBuffer = draw.m_instanceDataBuffer;
							currentState.m_instanceDataOffset = draw.m_instanceDataOffset;
							currentState.m_instanceDataStride = draw.m_instanceDataStride;

							bindAttribs = true;
						}

						if (currentState.m_indexBuffer.idx != draw.m_indexBuffer.idx)
						{
							currentState.m_indexBuffer = draw.m_indexBuffer;

							if (isValid(draw.m_indexBuffer) )
							{
								IndexBufferGL& ib = m_indexBuffers[draw.m_indexBuffer.idx];
								GL_CHECK(glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib.m_id) );
							}
							else
							{
								GL_CHECK(glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0) );
							}
						}

						if (currentState.m_startIndex != draw.m_startIndex)
						{
							currentState.m_startIndex = draw.m_startIndex;
						}

						if (0 != currentState.m_streamMask)
						{
							if (bindAttribs)
							{
								if (isValid(boundProgram) )
								{
									m_program[boundProgram.idx].unbindAttributes();
									m_program[boundProgram.idx].unbindInstanceData();
								}

								boundProgram = currentProgram;

								program.bindAttributesBegin();

								if (UINT32_MAX != draw.m_streamMask)
								{
									for (BitMaskToIndexIteratorT it(draw.m_streamMask); !it.isDone(); it.next() )
									{
										const uint8_t idx = it.idx;

										const VertexBufferGL& vb = m_vertexBuffers[draw.m_stream[idx].m_handle.idx];
										const uint16_t decl = isValid(draw.m_stream[idx].m_layoutHandle)
											? draw.m_stream[idx].m_layoutHandle.idx
											: vb.m_layoutHandle.idx;
										GL_CHECK(glBindBuffer(GL_ARRAY_BUFFER, vb.m_id) );
										program.bindAttributes(m_vertexLayouts[decl], draw.m_stream[idx].m_startVertex);
									}
								}

								if (isValid(draw.m_instanceDataBuffer) )
								{
									GL_CHECK(glBindBuffer(GL_ARRAY_BUFFER, m_vertexBuffers[draw.m_instanceDataBuffer.idx].m_id) );
									program.bindInstanceData(draw.m_instanceDataStride, draw.m_instanceDataOffset);
								}

								program.bindAttributesEnd();
							}
						}
					}

					if (0 != currentState.m_streamMask)
					{
						uint32_t numVertices = draw.m_numVertices;

						if (UINT32_MAX == numVertices)
						{
							for (BitMaskToIndexIteratorT it(draw.m_streamMask); !it.isDone(); it.next() )
							{
								const uint8_t idx = it.idx;

								const VertexBufferGL& vb = m_vertexBuffers[draw.m_stream[idx].m_handle.idx];
								uint16_t decl = isValid(draw.m_stream[idx].m_layoutHandle) ? draw.m_stream[idx].m_layoutHandle.idx : vb.m_layoutHandle.idx;
								const VertexLayout& layout = m_vertexLayouts[decl];

								numVertices = bx::min(numVertices, vb.m_size/layout.m_stride);
							}
						}

						uint32_t numIndices        = 0;
						uint32_t numPrimsSubmitted = 0;
						uint32_t numInstances      = 0;
						uint32_t numPrimsRendered  = 0;
						uint32_t numDrawIndirect   = 0;

						const bool issueOcclusionQuery = hasOcclusionQuery && !eglWindowView
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
							&& m_occlusionQuerySupport && allowEglGlCall()
#endif
							&& m_occlusionQuery.begin(_render, draw.m_occlusionQuery);

						if (isValid(draw.m_indirectBuffer) )
						{
							const VertexBufferGL& vb = m_vertexBuffers[draw.m_indirectBuffer.idx];
							if (currentState.m_indirectBuffer.idx != draw.m_indirectBuffer.idx)
							{
								currentState.m_indirectBuffer = draw.m_indirectBuffer;
								GL_CHECK(glBindBuffer(GL_DRAW_INDIRECT_BUFFER, vb.m_id) );
							}

							uint32_t numOffsetIndirect = 0;
							if (isValid(draw.m_numIndirectBuffer) )
							{
								if (currentState.m_numIndirectBuffer.idx != draw.m_numIndirectBuffer.idx)
								{
									const IndexBufferGL& nb = m_indexBuffers[draw.m_numIndirectBuffer.idx];
									currentState.m_numIndirectBuffer = draw.m_numIndirectBuffer;
									GL_CHECK(glBindBuffer(GL_PARAMETER_BUFFER_ARB, nb.m_id) );
								}

								numOffsetIndirect = draw.m_numIndirectIndex * sizeof(uint32_t);
							}

							if (isValid(draw.m_indexBuffer) )
							{
								const IndexBufferGL& ib = m_indexBuffers[draw.m_indexBuffer.idx];
								const bool hasIndex16 = 0 == (ib.m_flags & BGFX_BUFFER_INDEX32);
								const GLenum indexFormat = hasIndex16
									? GL_UNSIGNED_SHORT
									: GL_UNSIGNED_INT
									;

								numDrawIndirect = UINT32_MAX == draw.m_numIndirect
									? vb.m_size/BGFX_CONFIG_DRAW_INDIRECT_STRIDE
									: draw.m_numIndirect
									;

								uintptr_t args = draw.m_startIndirect * BGFX_CONFIG_DRAW_INDIRECT_STRIDE;

								if (isValid(draw.m_numIndirectBuffer) )
								{
									GL_CHECK(glMultiDrawElementsIndirectCount(prim.m_type, indexFormat
										, (void*)args
										, numOffsetIndirect
										, numDrawIndirect
										, BGFX_CONFIG_DRAW_INDIRECT_STRIDE
										) );
								}
								else
								{
									GL_CHECK(glMultiDrawElementsIndirect(prim.m_type, indexFormat
										, (void*)args
										, numDrawIndirect
										, BGFX_CONFIG_DRAW_INDIRECT_STRIDE
										) );
								}
							}
							else
							{
								numDrawIndirect = UINT32_MAX == draw.m_numIndirect
									? vb.m_size/BGFX_CONFIG_DRAW_INDIRECT_STRIDE
									: draw.m_numIndirect
									;

								uintptr_t args = draw.m_startIndirect * BGFX_CONFIG_DRAW_INDIRECT_STRIDE;

								if (isValid(draw.m_numIndirectBuffer) )
								{
									GL_CHECK(glMultiDrawArraysIndirectCount(prim.m_type
										, (void*)args
										, numOffsetIndirect
										, numDrawIndirect
										, BGFX_CONFIG_DRAW_INDIRECT_STRIDE
										) );
								}
								else
								{
									GL_CHECK(glMultiDrawArraysIndirect(prim.m_type
										, (void*)args
										, numDrawIndirect
										, BGFX_CONFIG_DRAW_INDIRECT_STRIDE
										) );
								}
							}
						}
						else
						{
							if (isValid(currentState.m_indirectBuffer) )
							{
								currentState.m_indirectBuffer = BGFX_INVALID_HANDLE;
								GL_CHECK(glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0) );

								if (isValid(currentState.m_numIndirectBuffer) )
								{
									currentState.m_numIndirectBuffer = BGFX_INVALID_HANDLE;
									GL_CHECK(glBindBuffer(GL_PARAMETER_BUFFER_ARB, 0) );
								}
							}

							if (isValid(draw.m_indexBuffer) )
							{
								const IndexBufferGL& ib  = m_indexBuffers[draw.m_indexBuffer.idx];
								const bool isIndex16     = draw.isIndex16();
								const uint32_t indexSize = isIndex16 ? 2 : 4;
								const GLenum indexFormat = isIndex16
									? GL_UNSIGNED_SHORT
									: GL_UNSIGNED_INT
									;

								if (UINT32_MAX == draw.m_numIndices)
								{
									numIndices        = ib.m_size/indexSize;
									numPrimsSubmitted = numIndices/prim.m_div - prim.m_sub;
									numInstances      = draw.m_numInstances;
									numPrimsRendered  = numPrimsSubmitted*draw.m_numInstances;

									GL_CHECK(glDrawElementsInstanced(prim.m_type
										, numIndices
										, indexFormat
										, (void*)0
										, draw.m_numInstances
										) );
								}
								else if (prim.m_min <= draw.m_numIndices)
								{
									numIndices        = draw.m_numIndices;
									numPrimsSubmitted = numIndices/prim.m_div - prim.m_sub;
									numInstances      = draw.m_numInstances;
									numPrimsRendered  = numPrimsSubmitted*draw.m_numInstances;

									GL_CHECK(glDrawElementsInstanced(prim.m_type
										, numIndices
										, indexFormat
										, (void*)(uintptr_t)(draw.m_startIndex*indexSize)
										, draw.m_numInstances
										) );
								}
							}
							else
							{
								numPrimsSubmitted = numVertices/prim.m_div - prim.m_sub;
								numInstances      = draw.m_numInstances;
								numPrimsRendered  = numPrimsSubmitted*draw.m_numInstances;

								GL_CHECK(glDrawArraysInstanced(prim.m_type
									, 0
									, numVertices
									, draw.m_numInstances
									) );
							}
						}

						if (issueOcclusionQuery)
						{
							m_occlusionQuery.end(_render);
#if BGFX_USE_EGL && BX_PLATFORM_LINUX
							if (!allowEglGlCall() )
							{
								m_occlusionQuery.fail(_render, draw.m_occlusionQuery);
							}
#endif
						}

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
						m_eglViewFault.m_acceptedItem |= 0 != (numPrimsSubmitted | numDrawIndirect);
#endif
						statsNumPrimsSubmitted[primIndex] += numPrimsSubmitted;
						statsNumPrimsRendered[primIndex]  += numPrimsRendered;
						statsNumInstances[primIndex]      += numInstances;
						statsNumIndices += numIndices;
					}
				}
			}

#if BGFX_USE_EGL && BX_PLATFORM_LINUX
			finishEglView();
			for (uint32_t ii = 1; ii < m_numWindows; ++ii)
			{
				FrameBufferGL& fb = m_frameBuffers[m_windows[ii].idx];
				if (!fb.m_eglFrameFailed && fb.m_needPresent && 0 != fb.m_eglLastWindowFault)
				{
					bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL GL fault #%u action=resume-window window=%u frame=%u window_generation=%u\n"
						, fb.m_eglLastWindowFault, m_windows[ii].idx, m_eglFrameNum, fb.m_eglWindowGeneration);
					notifyEglFault(OpenGLFaultAction::ResumeWindow, fb.m_eglLastWindowFault, m_windows[ii]);
					finishEglGlFault(fb.m_eglLastWindowFault);
					fb.m_eglLastWindowFault = 0;
				}
			}
#endif
			if (isValid(boundProgram) )
			{
				m_program[boundProgram.idx].unbindAttributes();
				boundProgram = BGFX_INVALID_HANDLE;
			}

			if (wasCompute)
			{
				setViewType(view, "C");
				BGFX_GL_PROFILER_END();
				BGFX_GL_PROFILER_BEGIN(view, kColorCompute);
			}

#if BGFX_USE_EGL
			// Blit-only views do not enter the draw loop or resolve the last target.
			resolveFrameBuffer(BGFX_INVALID_HANDLE);
#endif
			submitBlit(bs, BGFX_CONFIG_MAX_VIEWS);
#if BGFX_USE_EGL
			discardFrameBuffer();
			m_fbh = BGFX_INVALID_HANDLE;
			m_fbDiscard = BGFX_CLEAR_NONE;
			m_rtMsaa = false;
#else
			blitMsaaFbo();
#endif

			if (0 < _render->m_numRenderItems)
			{
				if (0 != (m_resolution.reset & BGFX_RESET_FLUSH_AFTER_RENDER) )
				{
					GL_CHECK(glFlush() );
				}

#if !BGFX_USE_EGL
				captureElapsed = -bx::getHPCounter();
				capture();
				captureElapsed += bx::getHPCounter();
#endif

				profiler.end();
			}

			if (m_srgbWriteControlSupport
			&& (!BX_ENABLED(BGFX_USE_EGL) || eglWindowView) )
			{
				// switch state back to default for cases when the on-screen draw is done externally
				GL_CHECK(glDisable(GL_FRAMEBUFFER_SRGB) );
			}
		}

		BGFX_GL_PROFILER_END();

		if (!restoreDefaultContext() )
		{
#if BGFX_USE_WGL
			m_gpuTimer.cancel(frameQueryIdx);
#endif
			return;
		}
#if BGFX_USE_EGL
		if (0 == (_render->m_debug & BGFX_DEBUG_IFH) )
		{
			// The main MSAA FBO belongs to the main context, even when a window drew last.
			bool captureReady = true;
#if BX_PLATFORM_LINUX
			captureReady = 0 == m_eglFrameResourceFault && 0 == m_eglMainOutputFault;
			if (captureReady)
			{
				EglGlFaultScope fault;
				fault.begin(m_glctx, "resolve-backbuffer", m_eglFrameNum, UINT16_MAX, UINT16_MAX
					, NULL, m_msaaBackBufferFbo, m_vao);
				blitMsaaFbo();
				if (const uint32_t id = fault.finish(); 0 != id)
				{
					suppressEglMainOutput(id);
					captureReady = false;
				}
			}
#else
			blitMsaaFbo();
#endif
			m_currentFbo = m_backBufferFbo;
			GL_CHECK(glBindFramebuffer(GL_FRAMEBUFFER, m_currentFbo) );
			if (captureReady && 0 < _render->m_numRenderItems)
			{
				captureElapsed = -bx::getHPCounter();
				capture();
				captureElapsed += bx::getHPCounter();
			}
			if (m_srgbWriteControlSupport)
			{
				GL_CHECK(glDisable(GL_FRAMEBUFFER_SRGB) );
			}
		}
#endif
		int64_t timeEnd = bx::getHPCounter();
		int64_t frameTime = timeEnd - timeBegin;

		static int64_t min = frameTime;
		static int64_t max = frameTime;
		min = min > frameTime ? frameTime : min;
		max = max < frameTime ? frameTime : max;

		static uint32_t maxGpuLatency = 0;
		static double   maxGpuElapsed = 0.0f;
		double elapsedGpuMs = 0.0;

		if (UINT32_MAX != frameQueryIdx)
		{
			m_gpuTimer.end(frameQueryIdx);

			const TimerQueryGL::Result& result = m_gpuTimer.m_result[BGFX_CONFIG_MAX_VIEWS];
			double toGpuMs = 1000.0 / 1e9;
			elapsedGpuMs   = (result.m_end - result.m_begin) * toGpuMs;
			maxGpuElapsed  = elapsedGpuMs > maxGpuElapsed ? elapsedGpuMs : maxGpuElapsed;

			maxGpuLatency = bx::max<int32_t>(maxGpuLatency, result.m_pending-1);
		}

		const int64_t timerFreq = bx::getHPFrequency();

		Stats& perfStats = _render->m_perfStats;
		perfStats.cpuTimeBegin  = timeBegin;
		perfStats.cpuTimeEnd    = timeEnd;
		perfStats.cpuTimerFreq  = timerFreq;
		const TimerQueryGL::Result& result = m_gpuTimer.m_result[BGFX_CONFIG_MAX_VIEWS];
		const bool hasGpuSample = !BX_ENABLED(BGFX_USE_EGL && BX_PLATFORM_LINUX) || UINT32_MAX != frameQueryIdx;
		perfStats.gpuTimeBegin  = hasGpuSample ? result.m_begin : 0;
		perfStats.gpuTimeEnd    = hasGpuSample ? result.m_end : 0;
		perfStats.gpuTimerFreq  = 1000000000;
		perfStats.numDraw       = statsKeyType[0];
		perfStats.numCompute    = statsKeyType[1];
		perfStats.numBlit       = _render->m_numBlitItems;
		perfStats.maxGpuLatency = maxGpuLatency;
		perfStats.gpuFrameNum   = hasGpuSample ? result.m_frameNum : 0;
		bx::memCopy(perfStats.numPrims, statsNumPrimsRendered, sizeof(perfStats.numPrims) );
		perfStats.gpuMemoryMax  = -INT64_MAX;
		perfStats.gpuMemoryUsed = -INT64_MAX;

		if (_render->m_debug & (BGFX_DEBUG_IFH|BGFX_DEBUG_STATS) )
		{
			BGFX_GL_PROFILER_BEGIN_LITERAL("debugstats", kColorFrame);

			m_needPresent = true;
			TextVideoMem& tvm = m_textVideoMem;

			static int64_t next = timeEnd;

			if (timeEnd >= next)
			{
				next = timeEnd + timerFreq;
				double freq = double(timerFreq);
				double toMs = 1000.0/freq;

				tvm.clear();
				uint16_t pos = 0;
				tvm.printf(0, pos++, BGFX_CONFIG_DEBUG ? 0x8c : 0x8f
					, " %s / " BX_COMPILER_NAME
					  " / " BX_CPU_NAME
					  " / " BX_ARCH_NAME
					  " / " BX_PLATFORM_NAME
					  " / Version 1.%d.%d (commit: " BGFX_REV_SHA1 ")"
					, getRendererName()
					, BGFX_API_VERSION
					, BGFX_REV_NUMBER
					);

				tvm.printf(0, pos++, 0x8f, "       Vendor: %s ", m_vendor);
				tvm.printf(0, pos++, 0x8f, "     Renderer: %s ", m_renderer);
				tvm.printf(0, pos++, 0x8f, "      Version: %s ", m_version);
				tvm.printf(0, pos++, 0x8f, " GLSL version: %s ", m_glslVersion);

				char processMemoryUsed[16];
				bx::prettify(processMemoryUsed, BX_COUNTOF(processMemoryUsed), bx::getProcessMemoryUsed() );
				tvm.printf(0, pos++, 0x8f, "       Memory: %s (process) ", processMemoryUsed);

				pos = 10;
				tvm.printf(10, pos++, 0x8b, "        Frame: %7.3f, % 7.3f \x1f, % 7.3f \x1e [ms] / % 6.2f FPS "
					, double(frameTime)*toMs
					, double(min)*toMs
					, double(max)*toMs
					, freq/frameTime
					);

				const uint32_t msaa = (m_resolution.reset&BGFX_RESET_MSAA_MASK)>>BGFX_RESET_MSAA_SHIFT;
				tvm.printf(10, pos++, 0x8b, "  Reset flags: [%c] vsync, [%c] MSAAx%d, [%c] MaxAnisotropy "
					, !!(m_resolution.reset&BGFX_RESET_VSYNC) ? '\xfe' : ' '
					, 0 != msaa ? '\xfe' : ' '
					, 1<<msaa
					, !!(m_resolution.reset&BGFX_RESET_MAXANISOTROPY) ? '\xfe' : ' '
					);

				double elapsedCpuMs = double(frameTime)*toMs;
				tvm.printf(10, pos++, 0x8b, "    Submitted: %5d (draw %5d, compute %4d) / Binds: %4d / CPU %7.4f [ms] %c GPU %7.4f [ms] (latency %d) "
					, _render->m_numRenderItems
					, statsKeyType[0]
					, statsKeyType[1]
					, _render->m_numRenderBinds
					, elapsedCpuMs
					, elapsedCpuMs > elapsedGpuMs ? '>' : '<'
					, maxGpuElapsed
					, maxGpuLatency
					);
				maxGpuLatency = 0;
				maxGpuElapsed = 0.0;

				for (uint32_t ii = 0; ii < BX_COUNTOF(s_primInfo); ++ii)
				{
					tvm.printf(10, pos++, 0x8b, "   %10s: %7d (#inst: %5d), submitted: %7d "
						, getName(Topology::Enum(ii) )
						, statsNumPrimsRendered[ii]
						, statsNumInstances[ii]
						, statsNumPrimsSubmitted[ii]
						);
				}

				if (NULL != m_renderdocdll)
				{
					tvm.printf(tvm.m_width-27, 0, 0x4f, " [F11 - RenderDoc capture] ");
				}

				tvm.printf(10, pos++, 0x8b, "      Indices: %7d ", statsNumIndices);
				tvm.printf(10, pos++, 0x8b, "     DVB size: %7d ", _render->m_vboffset);
				tvm.printf(10, pos++, 0x8b, "     DIB size: %7d ", _render->m_iboffset);

				pos++;
				tvm.printf(10, pos++, 0x8b, " State cache:     ");
				tvm.printf(10, pos++, 0x8b, " Sampler ");
				tvm.printf(10, pos++, 0x8b, " %6d  "
					, m_samplerStateCache.getCount()
					);

#if BGFX_CONFIG_RENDERER_OPENGL
				if (s_extension[Extension::ATI_meminfo].m_supported)
				{
					GLint vboFree[4];
					GL_CHECK(glGetIntegerv(GL_VBO_FREE_MEMORY_ATI, vboFree) );

					GLint texFree[4];
					GL_CHECK(glGetIntegerv(GL_TEXTURE_FREE_MEMORY_ATI, texFree) );

					GLint rbfFree[4];
					GL_CHECK(glGetIntegerv(GL_RENDERBUFFER_FREE_MEMORY_ATI, rbfFree) );

					pos++;
					tvm.printf(10, pos++, 0x8c, " -------------|    free|  free b|     aux|  aux fb ");

					char tmp0[16];
					char tmp1[16];
					char tmp2[16];
					char tmp3[16];

					bx::prettify(tmp0, BX_COUNTOF(tmp0), vboFree[0]);
					bx::prettify(tmp1, BX_COUNTOF(tmp1), vboFree[1]);
					bx::prettify(tmp2, BX_COUNTOF(tmp2), vboFree[2]);
					bx::prettify(tmp3, BX_COUNTOF(tmp3), vboFree[3]);
					tvm.printf(10, pos++, 0x8b, "           VBO: %10s, %10s, %10s, %10s ", tmp0, tmp1, tmp2, tmp3);

					bx::prettify(tmp0, BX_COUNTOF(tmp0), texFree[0]);
					bx::prettify(tmp1, BX_COUNTOF(tmp1), texFree[1]);
					bx::prettify(tmp2, BX_COUNTOF(tmp2), texFree[2]);
					bx::prettify(tmp3, BX_COUNTOF(tmp3), texFree[3]);
					tvm.printf(10, pos++, 0x8b, "       Texture: %10s, %10s, %10s, %10s ", tmp0, tmp1, tmp2, tmp3);

					bx::prettify(tmp0, BX_COUNTOF(tmp0), rbfFree[0]);
					bx::prettify(tmp1, BX_COUNTOF(tmp1), rbfFree[1]);
					bx::prettify(tmp2, BX_COUNTOF(tmp2), rbfFree[2]);
					bx::prettify(tmp3, BX_COUNTOF(tmp3), rbfFree[3]);
					tvm.printf(10, pos++, 0x8b, " Render Buffer: %10s, %10s, %10s, %10s ", tmp0, tmp1, tmp2, tmp3);
				}
				else if (s_extension[Extension::NVX_gpu_memory_info].m_supported)
				{
					GLint dedicated;
					GL_CHECK(glGetIntegerv(GL_GPU_MEMORY_INFO_DEDICATED_VIDMEM_NVX, &dedicated) );

					GLint totalAvail;
					GL_CHECK(glGetIntegerv(GL_GPU_MEMORY_INFO_TOTAL_AVAILABLE_MEMORY_NVX, &totalAvail) );
					GLint currAvail;
					GL_CHECK(glGetIntegerv(GL_GPU_MEMORY_INFO_CURRENT_AVAILABLE_VIDMEM_NVX, &currAvail) );

					GLint evictedCount;
					GL_CHECK(glGetIntegerv(GL_GPU_MEMORY_INFO_EVICTION_COUNT_NVX, &evictedCount) );

					GLint evictedMemory;
					GL_CHECK(glGetIntegerv(GL_GPU_MEMORY_INFO_EVICTED_MEMORY_NVX, &evictedMemory) );

					pos++;

					char tmp0[16];
					char tmp1[16];

					bx::prettify(tmp0, BX_COUNTOF(tmp0), dedicated);
					tvm.printf(10, pos++, 0x8b, " Dedicated: %10s ", tmp0);

					bx::prettify(tmp0, BX_COUNTOF(tmp0), currAvail);
					bx::prettify(tmp1, BX_COUNTOF(tmp1), totalAvail);
					tvm.printf(10, pos++, 0x8b, " Available: %10s / %10s ", tmp0, tmp1);

					bx::prettify(tmp0, BX_COUNTOF(tmp0), evictedCount);
					bx::prettify(tmp1, BX_COUNTOF(tmp1), evictedMemory);
					tvm.printf(10, pos++, 0x8b, "  Eviction: %10s / %10s ", tmp0, tmp1);
				}
#endif // BGFX_CONFIG_RENDERER_OPENGL

				pos++;
				double captureMs = double(captureElapsed)*toMs;
				tvm.printf(10, pos++, 0x8b, "     Capture: %7.4f [ms] ", captureMs);

				uint8_t attr[2] = { 0x8c, 0x8a };
				uint8_t attrIndex = _render->m_waitSubmit < _render->m_waitRender;
				tvm.printf(10, pos++, attr[attrIndex&1], " Submit wait: %7.4f [ms] ", double(_render->m_waitSubmit)*toMs);
				tvm.printf(10, pos++, attr[(attrIndex+1)&1], " Render wait: %7.4f [ms] ", double(_render->m_waitRender)*toMs);

				min = frameTime;
				max = frameTime;
			}

			dbgTextSubmit(this, _textVideoMemBlitter, tvm);

			BGFX_GL_PROFILER_END();
		}
		else if (_render->m_debug & BGFX_DEBUG_TEXT)
		{
			BGFX_GL_PROFILER_BEGIN_LITERAL("debugtext", kColorFrame);

			dbgTextSubmit(this, _textVideoMemBlitter, _render->m_textVideoMem);

			BGFX_GL_PROFILER_END();
		}

		if (0 != m_vao)
		{
			GL_CHECK(glBindVertexArray(0) );
		}
	}
} } // namespace bgfx

#else

namespace bgfx { namespace gl
{
	RendererContextI* rendererCreate(const Init& _init)
	{
		BX_UNUSED(_init);
		return NULL;
	}

	void rendererDestroy()
	{
	}
} /* namespace gl */ } // namespace bgfx

#endif // (BGFX_CONFIG_RENDERER_OPENGLES || BGFX_CONFIG_RENDERER_OPENGL)

#if BX_PLATFORM_WINDOWS
namespace bgfx { namespace gl
{
	bool createWglWindowFrameBuffer(FrameBufferHandle _handle, void* _nwh, uint32_t _width, uint32_t _height, uint32_t _generation)
	{
#if BGFX_USE_WGL && BGFX_CONFIG_RENDERER_OPENGL
		if (NULL != s_renderGL)
		{
			s_renderGL->createWglWindowFrameBuffer(_handle, _nwh, _width, _height, _generation);
			return true;
		}
#else
		BX_UNUSED(_handle, _nwh, _width, _height, _generation);
#endif
		return false;
	}
} }
#endif

#if BX_PLATFORM_LINUX || BX_PLATFORM_WINDOWS
namespace bgfx { namespace gl
{
	void getWindowFrameBufferExtent(FrameBufferHandle _handle, uint16_t& _width, uint16_t& _height)
	{
#if BGFX_USE_WGL || (BX_PLATFORM_LINUX && BGFX_USE_EGL && (BGFX_CONFIG_RENDERER_OPENGLES || BGFX_CONFIG_RENDERER_OPENGL))
		if (NULL != s_renderGL)
		{
			s_renderGL->getWindowFrameBufferExtent(_handle, _width, _height);
		}
#else
		BX_UNUSED(_handle, _width, _height);
#endif
	}
} }
#endif

#if BX_PLATFORM_LINUX
namespace bgfx { namespace gl
{
	uint32_t prepareEglResourceCommands(uint32_t _frame, const char* _phase)
	{
#if BGFX_USE_EGL && (BGFX_CONFIG_RENDERER_OPENGLES || BGFX_CONFIG_RENDERER_OPENGL)
		return NULL != s_renderGL ? s_renderGL->prepareResourceCommands(_frame, _phase) : 0;
#else
		BX_UNUSED(_frame, _phase);
		return 0;
#endif
	}

	uint32_t eglResourceContextFault()
	{
#if BGFX_USE_EGL && (BGFX_CONFIG_RENDERER_OPENGLES || BGFX_CONFIG_RENDERER_OPENGL)
		return NULL != s_renderGL ? s_renderGL->resourceContextFault() : 0;
#else
		return 0;
#endif
	}

	void abandonEglResourceContext()
	{
#if BGFX_USE_EGL && (BGFX_CONFIG_RENDERER_OPENGLES || BGFX_CONFIG_RENDERER_OPENGL)
		s_renderGL->abandonResourceContext();
#endif
	}

	bool createEglWindowFrameBuffer(FrameBufferHandle _handle, void* _nwh, uint32_t _width, uint32_t _height, uint32_t _generation, uint32_t _deferredFault)
	{
#if BGFX_USE_EGL && (BGFX_CONFIG_RENDERER_OPENGLES || BGFX_CONFIG_RENDERER_OPENGL)
		if (NULL != s_renderGL)
		{
			s_renderGL->createEglWindowFrameBuffer(_handle, _nwh, _width, _height, _generation, _deferredFault);
			return true;
		}
#else
		BX_UNUSED(_handle, _nwh, _width, _height, _generation, _deferredFault);
#endif
		return false;
	}
} }
#endif
