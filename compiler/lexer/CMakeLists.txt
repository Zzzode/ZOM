set(LEXER_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/contextual-lexer.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/lexer.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/token.cc
)

add_library(lexer STATIC ${LEXER_SRC})
target_link_libraries(lexer PUBLIC source syntax_kinds PRIVATE diagnostics lexical)
