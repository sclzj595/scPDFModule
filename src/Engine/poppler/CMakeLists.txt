# poppler-qt 适配层
target_sources(scpdf_core PRIVATE
  PopplerDocument.cpp
  PopplerDocument.h
  PopplerErrorMap.cpp
  PopplerErrorMap.h
)

if(_pop_inc)
  target_include_directories(scpdf_core PUBLIC ${_pop_inc})
elseif(SC_POPPLER_INCLUDE_DIR)
  target_include_directories(scpdf_core PUBLIC ${SC_POPPLER_INCLUDE_DIR})
  if(SC_POPPLER_OFFICIAL_INCLUDE_DIR)
    target_include_directories(scpdf_core PUBLIC ${SC_POPPLER_OFFICIAL_INCLUDE_DIR})
  endif()
endif()

if(_pop_link_dirs)
  target_link_directories(scpdf_core PUBLIC ${_pop_link_dirs})
endif()

if(_pop_lib)
  target_link_libraries(scpdf_core PUBLIC ${_pop_lib})
elseif(SC_POPPLER_LIBRARY)
  target_link_libraries(scpdf_core PUBLIC ${SC_POPPLER_LIBRARY})
endif()
