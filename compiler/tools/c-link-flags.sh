# c-link-flags.sh: what a compiled Rae program links on this system (src/main.c,
# gcc_link_c_to_binary), for the checks that compile its C themselves. Sourced; sets C_LINK_FLAGS.
case "$(uname -s)" in
  Darwin) C_LINK_FLAGS="-framework Foundation -framework ImageIO -framework CoreGraphics -lm -lpthread" ;;
  MSYS*|MINGW*|CLANG*|UCRT*|CYGWIN*) C_LINK_FLAGS="-Wl,--stack,67108864 -lm -lpthread -lws2_32 -lavrt" ;;
  *) C_LINK_FLAGS="-lm -lpthread -ldl" ;;
esac
