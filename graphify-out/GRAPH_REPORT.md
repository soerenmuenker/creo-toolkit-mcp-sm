# Graph Report - Toolkit  (2026-12-01)

## Corpus Check
- 40 files · ~53,414 words
- Verdict: corpus is large enough that graph structure adds value.
- Unclassified: 10 file(s) not represented in the graph (top: (none) 9, .in 1)

## Summary
- 849 nodes · 2684 edges · 32 communities (24 shown, 8 thin omitted)
- Extraction: 90% EXTRACTED · 10% INFERRED · 0% AMBIGUOUS · INFERRED: 272 edges (avg confidence: 0.87)
- Token cost: 0 input · 0 output

## Community Hubs (Navigation)
- Vector Math and Test Expectations
- Customer JSON Adapter
- cJSON Library Core
- Creo Bridge Spike Helpers
- Bridge Command Handlers
- Converter and Translation Tests
- Phase 0 Spike and Bridge Build
- Model Plan Builder
- Sketch Parsing
- Parameter Relation Binding
- cJSON Parser
- Creo Surface Callbacks
- Model Plan MCP Tools
- Bridge Client Connection
- Bridge Client and Server Tools
- Sketch Section Builder
- Model Ops Dimensions
- Model Config and Sketched Features
- Relation and Explore Tools
- Drawing IR Datums
- Creo Element Helpers
- Parameter Specs
- Geometry Helpers and Cosmetic Threads
- Part Verification
- Snapshot Tool
- Project Root

## God Nodes (most connected - your core abstractions)
1. `cJSON` - 119 edges
2. `ModelPlan` - 31 edges
3. `Translator` - 29 edges
4. `cJSON_Delete()` - 28 edges
5. `resolve_part()` - 26 edges
6. `cJSON_bool` - 26 edges
7. `_Converter` - 26 edges
8. `convert()` - 26 edges
9. `pro_fail()` - 24 edges
10. `create_sketched()` - 24 edges

## Surprising Connections (you probably didn't know these)
- `Recommended Creo build (clean design intent)` --semantically_similar_to--> `Named design-intent dimensions by default`  [INFERRED] [semantically similar]
  docs/customer_json_analysis.md → README.md
- `test_non_mm_units_rejected()` --uses--> `AdapterError`  [INFERRED]
  tests/test_customer_adapter.py → creo_mcp_sm/adapters/customer_json.py
- `test_unknown_thread_rejected()` --uses--> `AdapterError`  [INFERRED]
  tests/test_customer_adapter.py → creo_mcp_sm/adapters/customer_json.py
- `test_unsupported_kind_is_rejected()` --uses--> `AdapterError`  [INFERRED]
  tests/test_customer_adapter.py → creo_mcp_sm/adapters/customer_json.py
- `test_creo_name()` --calls--> `creo_name()`  [EXTRACTED]
  tests/test_customer_adapter.py → creo_mcp_sm/adapters/customer_json.py

## Import Cycles
- None detected.

## Communities (32 total, 8 thin omitted)

### Community 0 - "Vector Math and Test Expectations"
Cohesion: 0.07
Nodes (41): add(), cross(), dim_symbol(), dot(), Expected, line(), mul(), norm() (+33 more)

### Community 1 - "Customer JSON Adapter"
Cohesion: 0.07
Nodes (33): AdapterError, _add(), Body, BodySegment, _close(), convert_file(), _Converter, creo_name() (+25 more)

### Community 2 - "cJSON Library Core"
Cohesion: 0.06
Nodes (58): add_item_to_array(), add_item_to_object(), cast_away_const(), cJSON_AddFalseToObject(), cJSON_AddItemReferenceToArray(), cJSON_AddItemReferenceToObject(), cJSON_AddItemToObjectCS(), cJSON_AddNullToObject() (+50 more)

### Community 3 - "Creo Bridge Spike Helpers"
Cohesion: 0.05
Nodes (25): add_compound(), add_double(), add_int(), add_ref(), build_rect_section(), create_extrude(), datum_plane_select(), elem_get() (+17 more)

### Community 4 - "Bridge Command Handlers"
Cohesion: 0.14
Nodes (53): cmd_config(), cmd_cosmetic_thread(), cmd_dimension_list(), cmd_dimension_set(), cmd_dump_tree(), cmd_extrude(), cmd_feature_delete(), cmd_feature_status() (+45 more)

### Community 5 - "Converter and Translation Tests"
Cohesion: 0.08
Nodes (43): convert(), translate(), FakeBridge, plan(), plane_of(), sketch_points(), step_of(), test_all_sketch_points_lie_on_their_plane() (+35 more)

### Community 6 - "Phase 0 Spike and Bridge Build"
Cohesion: 0.07
Nodes (29): Bridge CMake build, cJSON v1.7.18 third-party library, creo_bridge shared library target, CREO_COMMON_FILES variable, protk.dat registration file, protk_settings interface target, spike_extrude async reference executable, Consistency checks (all pass) (+21 more)

### Community 7 - "Model Plan Builder"
Cohesion: 0.12
Nodes (13): arc(), build(), BuildReport, centerline(), _drop_unused_helper(), main(), _name_dims(), rnd() (+5 more)

### Community 8 - "Sketch Parsing"
Cohesion: 0.14
Nodes (31): get_bool(), get_vec3(), parse_dims(), parse_param_spec(), parse_sketch(), mo_dim, cJSON, child (+23 more)

### Community 9 - "Parameter Relation Binding"
Cohesion: 0.11
Nodes (18): _bind_relations(), _relation_lhs(), .venv/Scripts/python.exe, creo-mcp-sm, call(), payload(), root(), test_bind_relations() (+10 more)

### Community 10 - "cJSON Parser"
Cohesion: 0.16
Nodes (28): buffer_skip_whitespace(), case_insensitive_strcmp(), cJSON_bool, cJSON_Compare(), cJSON_Parse(), cJSON_ParseWithLength(), cJSON_ParseWithLengthOpts(), cJSON_ParseWithOpts() (+20 more)

### Community 11 - "Creo Surface Callbacks"
Cohesion: 0.15
Nodes (24): collect_surface_cb(), feat_dims_cb(), feature_by_name(), feature_failed(), feature_plane_item(), first_surface_cb(), mo_close_part(), mo_feature_dump_tree() (+16 more)

### Community 12 - "Model Plan MCP Tools"
Cohesion: 0.13
Nodes (14): build_model_plan(), check_model_plan(), close_part(), _compact_step(), creo_status(), customer_json_to_plan(), edit_model_plan(), get_model_plan_schema() (+6 more)

### Community 13 - "Bridge Client Connection"
Cohesion: 0.15
Nodes (6): BridgeClient, BridgeError, bridge_command(), run(), delete_parameter(), run()

### Community 14 - "Bridge Client and Server Tools"
Cohesion: 0.12
Nodes (7): _arc_radius(), bridge_command_help(), define_parameters(), _dim_value(), _pt(), rebuild_part(), test_sketch_dim_values()

### Community 15 - "Sketch Section Builder"
Cohesion: 0.19
Nodes (15): add_dims(), add_entity(), build_section(), circle_3pts(), dist2(), entity_distance(), max_shift(), mo_entity (+7 more)

### Community 16 - "Model Ops Dimensions"
Cohesion: 0.14
Nodes (7): dim_fill(), dim_visit_cb(), mo_create_part(), mo_dim_info, mo_dim_set(), model_exists(), surface_data()

### Community 17 - "Model Config and Sketched Features"
Cohesion: 0.16
Nodes (15): create_sketched(), mo_config_get(), mo_config_set(), mo_dim_cb, mo_ent_type, mo_extrude(), mo_feature_cb, mo_line_cb (+7 more)

### Community 18 - "Relation and Explore Tools"
Cohesion: 0.14
Nodes (11): _bridge(), run(), edit_relations(), run(), explore_part(), run(), list_parameters(), ParameterSpec (+3 more)

### Community 19 - "Drawing IR Datums"
Cohesion: 0.20
Nodes (11): _Base, DatumFeature, DatumRef, Dimension, DrawingIR, GtolFrame, Note, SurfaceFinish (+3 more)

### Community 20 - "Creo Element Helpers"
Cohesion: 0.32
Nodes (10): add_compound(), add_double(), add_int(), add_ref(), create_offset_plane(), create_thread(), elem_get(), mo_err_name() (+2 more)

### Community 21 - "Parameter Specs"
Cohesion: 0.22
Nodes (11): mo_param_set(), mo_param_spec, mo_param_value, param_fill(), param_visit_cb(), pv_from_pro(), pv_num(), pv_to_pro() (+3 more)

### Community 22 - "Geometry Helpers and Cosmetic Threads"
Cohesion: 0.31
Nodes (12): box_center_on_axis(), dot3(), item_plane_data(), mo_cosmetic_thread(), mo_datum_offset_plane(), mo_feature_delete(), plane_selection(), rename_feature() (+4 more)

### Community 23 - "Part Verification"
Cohesion: 0.36
Nodes (5): _verification_summary(), _verify(), verify_part(), save(), VerifyReport

## Ambiguous Edges - Review These
- `Keyway 6x3.5x56 on Ø20 end journal` → `Phase 0 environment findings`  [AMBIGUOUS]
  docs/customer_json_analysis.md · relation: conceptually_related_to

## Knowledge Gaps
- **19 isolated node(s):** `.venv/Scripts/python.exe`, `next`, `prev`, `child`, `type` (+14 more)
  These have ≤1 connection - possible missing edges or undocumented components. (Counts symbols only; 171 node(s) total have ≤1 connection when file, concept and rationale nodes are included.)
- **8 thin communities (<3 nodes) omitted from report** — run `graphify query` to explore isolated nodes.

## Suggested Questions
_Questions this graph is uniquely positioned to answer:_

- **Why does `cJSON` connect `Sketch Parsing` to `cJSON Library Core`, `cJSON Parser`, `Bridge Command Handlers`?**
  _High betweenness centrality (0.047) - this node is a cross-community bridge._
- **Are the 17 inferred relationships involving `ModelPlan` (e.g. with `convert()` and `convert_file()`) actually correct?**
  _`ModelPlan` has 17 INFERRED edges - model-reasoned connections that need verification._
- **What connects `.venv/Scripts/python.exe`, `next`, `prev` to the rest of the system?**
  _19 weakly-connected nodes found - possible documentation gaps or missing edges._
- **Should `Vector Math and Test Expectations` be split into smaller, more focused modules?**
  _Cohesion score 0.06837606837606838 - nodes in this community are weakly interconnected._
- **Why does `ModelPlan` connect `Customer JSON Adapter` to `Vector Math and Test Expectations`, `Converter and Translation Tests`, `Model Plan Builder`, `Model Plan MCP Tools`, `Bridge Client and Server Tools`, `Drawing IR Datums`, `Part Verification`?**
  _High betweenness centrality (0.025) - this node is a cross-community bridge._
- **Should `Customer JSON Adapter` be split into smaller, more focused modules?**
  _Cohesion score 0.07228915662650602 - nodes in this community are weakly interconnected._

### Low-confidence Hints
_AMBIGUOUS edges — the extractor was unsure. Verify before acting on these._

- **What is the exact relationship between `Keyway 6x3.5x56 on Ø20 end journal` and `Phase 0 environment findings`?**
  _Edge tagged AMBIGUOUS (relation: conceptually_related_to) - confidence is low._