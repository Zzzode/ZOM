add_library(syntax_kinds INTERFACE)

add_library(lexical STATIC unicode-data.cc utils.cc)
target_link_libraries(lexical PUBLIC syntax_kinds zc)
