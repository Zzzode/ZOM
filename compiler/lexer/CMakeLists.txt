set(LEXER_SRC 
  ${CMAKE_CURRENT_SOURCE_DIR}/lexer.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/token.cc
)

add_library(lexer STATIC ${LEXER_SRC})

add_library(lexical STATIC unicode-data.cc utils.cc)
target_link_libraries(lexical PUBLIC syntax_kinds zc)

target_link_libraries(lexer PUBLIC source syntax_kinds PRIVATE diagnostics lexical)
