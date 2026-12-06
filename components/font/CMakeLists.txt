# List every generated font here; an app only links the fonts it references.
idf_component_register(SRCS "font5x7.c"
                            "font_atkinson12.c" "font_atkinson14.c" "font_atkinson16.c" "font_atkinson24.c"
                            "font_atkinson_bold12.c" "font_atkinson_bold16.c" "font_atkinson_bold18.c" "font_atkinson_bold24.c"
                            "font_atkinson_bold40.c"
                       INCLUDE_DIRS "include")
