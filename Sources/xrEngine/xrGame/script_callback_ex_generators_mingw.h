////////////////////////////////////////////////////////////////////////////
//	Module 		: script_callback_ex_generators_mingw.h
//	Description : script_callback_ex_generators.h for standard preprocessors
//
//	script_callback_ex_generators.h relies on Visual C++'s preprocessor
//	(pasting '/' and '*' into comments, macro arguments that hold commas).
//	This generates the same operator() overloads for 0..8 arguments with
//	standard macros. Included in its place when building with MinGW-w64.
////////////////////////////////////////////////////////////////////////////

#define xr_cb_unparen(...)	__VA_ARGS__

#define xr_cb_function_body_ex(_tpl,_params,_c,_args,_object_args) \
	xr_cb_unparen _tpl\
	IC return_type operator() (xr_cb_unparen _params) _c\
	{\
		try {					\
			try {				\
				if (m_functor) {\
					VERIFY		(m_functor.is_valid());\
					if (m_object.is_valid()) {\
						VERIFY	(m_object.is_valid());\
						macros_return_operator (m_functor(xr_cb_unparen _object_args));\
					}\
					else\
						macros_return_operator (m_functor(xr_cb_unparen _args));\
				}\
			}\
			process_error\
			catch(std::exception &) {\
				ai().script_engine().print_output(ai().script_engine().lua(),"",LUA_ERRRUN);\
			}\
		}\
		catch (...) {\
			const_cast<CScriptCallbackEx<return_type>*>(this)->clear();\
		}			\
		macros_return_operator (0);\
	}

#define xr_cb_function_body(_tpl,_params,_args,_object_args) \
	xr_cb_function_body_ex(_tpl,_params,const,_args,_object_args)\
	xr_cb_function_body_ex(_tpl,_params,,_args,_object_args)

xr_cb_function_body((), (), (), (m_object))
xr_cb_function_body((template <typename _1>), (_1 __1), (__1), (m_object, __1))
xr_cb_function_body((template <typename _1, typename _2>), (_1 __1, _2 __2), (__1, __2), (m_object, __1, __2))
xr_cb_function_body((template <typename _1, typename _2, typename _3>), (_1 __1, _2 __2, _3 __3), (__1, __2, __3), (m_object, __1, __2, __3))
xr_cb_function_body((template <typename _1, typename _2, typename _3, typename _4>), (_1 __1, _2 __2, _3 __3, _4 __4), (__1, __2, __3, __4), (m_object, __1, __2, __3, __4))
xr_cb_function_body((template <typename _1, typename _2, typename _3, typename _4, typename _5>), (_1 __1, _2 __2, _3 __3, _4 __4, _5 __5), (__1, __2, __3, __4, __5), (m_object, __1, __2, __3, __4, __5))
xr_cb_function_body((template <typename _1, typename _2, typename _3, typename _4, typename _5, typename _6>), (_1 __1, _2 __2, _3 __3, _4 __4, _5 __5, _6 __6), (__1, __2, __3, __4, __5, __6), (m_object, __1, __2, __3, __4, __5, __6))
xr_cb_function_body((template <typename _1, typename _2, typename _3, typename _4, typename _5, typename _6, typename _7>), (_1 __1, _2 __2, _3 __3, _4 __4, _5 __5, _6 __6, _7 __7), (__1, __2, __3, __4, __5, __6, __7), (m_object, __1, __2, __3, __4, __5, __6, __7))
xr_cb_function_body((template <typename _1, typename _2, typename _3, typename _4, typename _5, typename _6, typename _7, typename _8>), (_1 __1, _2 __2, _3 __3, _4 __4, _5 __5, _6 __6, _7 __7, _8 __8), (__1, __2, __3, __4, __5, __6, __7, __8), (m_object, __1, __2, __3, __4, __5, __6, __7, __8))

#undef xr_cb_function_body
#undef xr_cb_function_body_ex
#undef xr_cb_unparen
