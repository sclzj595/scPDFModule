# 用法: cmake -DSRC=<src> -DDST=<dst> -P copy_if_absent.cmake
# 只在 DST 不存在时把 SRC 拷过去，避免覆盖用户已经改过的配置。
if(EXISTS "${SRC}" AND NOT EXISTS "${DST}")
  get_filename_component(_dst_dir "${DST}" DIRECTORY)
  file(MAKE_DIRECTORY "${_dst_dir}")
  file(COPY_FILE "${SRC}" "${DST}")
  message(STATUS "已放置默认配置 ${DST}")
endif()