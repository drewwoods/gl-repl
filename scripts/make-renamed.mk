# Old Make target names, each answered with its replacement:
#
#   $ make gl-tests
#   make gl-tests is now: make test-gl
#
# They fail rather than forward: a forwarder keeps the old name alive in
# scripts and muscle memory, and it is one more name in the namespace. This
# file is temporary - delete it together with its include in the Makefile.
#
# Nothing here is documented, listed by `make help`, or seen by the
# check-make-* guards, which read the Makefile itself.

define renamed_target
.PHONY: $(1)
$(1):
	@printf '%s\n' 'make $(1) is now: make $(2)' >&2; exit 2
endef
renamed = $(eval $(call renamed_target,$(strip $(1)),$(strip $(2))))

$(call renamed,analyze,                  show-analysis)
$(call renamed,app,                      build-app)
$(call renamed,assign-plot-demo,         build-demo-assign-plot)
$(call renamed,audit-editor-ownership,   show-editor-ownership)
$(call renamed,bench-csv,                bench FORMAT=csv)
$(call renamed,bench-glut-bitmap-build,  build-bench-glut-bitmap)
$(call renamed,bench-render-csv,         bench-render FORMAT=csv)
$(call renamed,bench-web-csv,            bench-web FORMAT=csv)
$(call renamed,bench-web-gl4es,          run-bench-gl4es)
$(call renamed,callgraph-files,          gen-callgraph-files)
$(call renamed,callgraph-graphviz,       gen-callgraph-graphviz)
$(call renamed,callgraph-html,           gen-callgraph-html)
$(call renamed,callgraph-profile,        gen-callgraph-profile)
$(call renamed,callgraph-static,         gen-callgraph-static)
$(call renamed,callgraph-static-entry,   gen-callgraph-entry)
$(call renamed,capacity-matrix,          show-capacity)
$(call renamed,color-picker-demo,        build-demo-color-picker)
$(call renamed,config-list,              show-config)
$(call renamed,coverage,                 test-coverage)
$(call renamed,cpuprof-demo,             build-demo-cpuprof)
$(call renamed,debug,                    all BUILD=debug)
$(call renamed,debug-msan,               build-msan)
$(call renamed,demos,                    build-demos)
$(call renamed,distclean,                clean-all)
$(call renamed,editor-demo,              build-demo-editor)
$(call renamed,extract,                  run-extract)
$(call renamed,fetch-music,              install-music)
$(call renamed,find-trailing-whitespace, show-trailing-whitespace)
$(call renamed,freeglut-clean,           clean-freeglut)
$(call renamed,freeglut-demos-web,       build-freeglut-demos)
$(call renamed,freeglut-demos-web-serve, run-freeglut-demos)
$(call renamed,gl-repl-unchained,        build-gl-repl-unchained)
$(call renamed,gl-tests,                 test-gl)
$(call renamed,glprobe,                  build-glprobe)
$(call renamed,glprobe-preload,          build-glprobe-preload)
$(call renamed,glut,                     build-gl-repl-glut)
$(call renamed,help-checks,              help-check)
$(call renamed,help-details,             help-all)
$(call renamed,icon-cube,                gen-icon-cube)
$(call renamed,icon-cube-strong,         gen-icon-cube-strong)
$(call renamed,icon-regen,               gen-icon-retro)
$(call renamed,keymap-list,              show-keymap)
$(call renamed,lines,                    show-lines)
$(call renamed,lines-test,               show-lines-test)
$(call renamed,memprof-demo,             build-demo-memprof)
$(call renamed,music-forget,             clean-music-answer)
$(call renamed,palette-list,             show-palette)
$(call renamed,rebuild-golden,           gen-golden)
$(call renamed,render3d-asset-builder,   build-asset-builder)
$(call renamed,render3d-demo,            build-demo-render3d)
$(call renamed,render3d-hot,             build-demo-render3d-hot)
$(call renamed,repl-demo,                build-demo-repl)
$(call renamed,repl-live-demo,           build-demo-repl-live)
$(call renamed,test-asan-ubsan,          test-asan)
$(call renamed,test-detailed,            test SKIP_CHECKS=1 TEST_VERBOSE=1 NO_SAN=0)
$(call renamed,test-gl-web,              test-web-gl)
$(call renamed,test-gl4es-ab,            test-web-gl4es-ab)
$(call renamed,test-no-checks,           test SKIP_CHECKS=1)
$(call renamed,test-one,                 test T=<name>)
$(call renamed,test-only,                test SKIP_CHECKS=1)
$(call renamed,test-stubs,               test)
$(call renamed,unicode-count,            show-unicode)
$(call renamed,variable-panel-demo,      build-demo-variable-panel)
$(call renamed,web,                      build-web)
$(call renamed,web-deploy,               release-web)
$(call renamed,web-deploy-status,        show-web-deploys)
$(call renamed,web-serve,                run-web)

# test-<name> used to only link the test and run-test-<name> ran it;
# test-<name> now runs it. FORCE, because .PHONY does not apply to patterns.
run-test-% run-test_%: FORCE
	@printf '%s\n' 'make $@ is now: make test-$(subst _,-,$*)' >&2; exit 2
