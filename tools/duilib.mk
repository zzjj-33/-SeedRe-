# PIT-012. Classic Duilib without the two ATL-only controls. File names are unique.
DUI_DIRS := $(DUI_ROOT) $(addprefix $(DUI_ROOT)/,Control Core Layout Utils)
DUI_CPP := $(filter-out %/UIFlash.cpp %/UIWebBrowser.cpp,$(foreach dir,$(DUI_DIRS),$(wildcard $(dir)/*.cpp)))
DUI_OBJS := $(addprefix $(OBJDIR)/duilib/,$(notdir $(DUI_CPP:.cpp=.o))) $(OBJDIR)/duilib/stb_image.o
vpath %.cpp $(DUI_DIRS)
$(OBJDIR)/duilib/%.o: %.cpp
	$(CXX_DUI) -MMD -MP -c $< -o $@
$(OBJDIR)/duilib/stb_image.o: $(DUI_ROOT)/Utils/stb_image.c
	$(CC_DUI) -MMD -MP -c $< -o $@
-include $(DUI_OBJS:.o=.d)
