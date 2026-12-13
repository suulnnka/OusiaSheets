# ousia-cli: the headless tool — recalculate, convert and inspect .ousia
# documents without the user interface.
add_executable(ousia-cli main.cpp)
target_link_libraries(ousia-cli PRIVATE
    ousia::build_options ousia::core ousia::storage ousia::formula ousia::sql ousia::io)
