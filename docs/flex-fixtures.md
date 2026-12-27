# Flex layout fixtures

Yoga d2023f775376c1e8bf7895983a0f2d34052d22c1, `gentest/fixtures/*.html` in document order with LTR expectations and configuration from `tests/generated/*.cpp`.
A shared case includes every node, including the root. The root's absolute positioning establishes the outer box.
Flex basis (points and percentages), independent growth and two-axis spacing are included in the shared set.

| File | Case | Coverage or missing feature |
| --- | --- | --- |
| YGFlexTest | `flex_basis_flex_grow_column` | shared |
| YGFlexTest | `flex_shrink_flex_grow_row` | shared |
| YGFlexTest | `flex_shrink_flex_grow_child_flex_shrink_other_child` | shared |
| YGFlexTest | `flex_basis_flex_grow_row` | shared |
| YGFlexTest | `flex_basis_flex_shrink_column` | shared |
| YGFlexTest | `flex_basis_flex_shrink_row` | shared |
| YGFlexTest | `flex_shrink_to_zero` | shared |
| YGFlexTest | `flex_basis_overrides_main_size` | shared |
| YGFlexTest | `flex_grow_shrink_at_most` | shared |
| YGFlexTest | `flex_grow_less_than_factor_one` | shared |
| YGFlexTest | `flex_basis_length_in_content_sized_row` | shared |
| YGFlexTest | `flex_basis_length_of_flexible_item_in_content_sized_row` | shared |
| YGFlexTest | `flex_basis_in_column_measured_then_stretched` | shared |
| YGFlexTest | `flex_basis_percent_in_content_sized_row` | shared |
| YGFlexTest | `flex_basis_percent_in_content_sized_column` | shared |
| YGFlexTest | `flex_basis_percent_in_row_with_known_width` | shared |
| YGFlexTest | `flex_basis_percent_in_grown_row` | shared |
| YGFlexTest | `flex_basis_length_in_content_sized_column` | shared |
| YGFlexTest | `flex_grow_from_flex_base_size` | shared |
| YGFlexTest | `flex_grow_with_minimum_beside_maximum` | shared |
| YGFlexTest | `flex_grow_with_cancelling_violations` | shared |
| YGFlexTest | `flex_shrink_with_cancelling_violations` | shared |
| YGFlexTest | `flex_shrink_with_maximum_beside_minimum` | shared |
| YGFlexTest | `flex_shrink_from_flex_base_size` | shared |
| YGFlexTest | `flex_grow_beside_item_frozen_at_maximum` | shared |
| YGFlexTest | `flex_shrink_beside_item_frozen_at_minimum` | shared |
| YGFlexTest | `flex_basis_percent_below_item_of_content_sized_row` | shared |
| YGFlexTest | `flex_basis_item_in_baseline_row_of_content_sized_row` | baseline alignment |
| YGFlexTest | `flex_basis_items_beside_baseline_item_in_content_sized_row` | align-self, baseline alignment |
| YGFlexTest | `flex_basis_length_flexes_in_fit_content_row` | margins, percentage limits |
| YGFlexTest | `flex_basis_length_flexes_in_content_sized_row_item` | shared |
| YGFlexTest | `flex_basis_length_flexes_in_row_wider_than_its_space` | align-self |
| YGFlexTest | `flex_basis_length_flexes_in_max_content_row` | shared |
| YGFlexTest | `flex_basis_length_flexes_in_max_content_row_with_stretch_flex_basis` | shared |
| YGFlexTest | `flex_basis_length_flexes_in_row_in_wrapping_column` | shared |
| YGFlexTest | `flex_basis_length_flexes_in_row_shrunk_to_its_space` | shared |
| YGFlexTest | `flex_basis_length_flexes_in_row_no_narrower_than_inflexible_item` | margins, percentage limits |
| YGFlexTest | `flex_basis_length_flexes_in_growing_scroll_row` | shared |
| YGFlexTest | `flex_basis_length_flexes_in_wrapping_row_within_max_width` | margins, out-of-flow or positioned item |
| YGFlexTest | `flex_basis_length_flexes_in_absolute_row_shrunk_to_its_space` | out-of-flow or positioned item |
| YGFlexTest | `flex_basis_length_flexes_in_row_of_flex_basis_item_in_max_content_column` | shared |
| YGFlexWrapTest | `wrap_row` | shared |
| YGFlexWrapTest | `wrap_row_align_items_flex_end` | shared |
| YGFlexWrapTest | `wrap_row_align_items_center` | shared |
| YGFlexWrapTest | `flex_wrap_children_with_min_main_overriding_flex_basis` | shared |
| YGFlexWrapTest | `flex_wrap_wrap_to_child_height` | shared |
| YGFlexWrapTest | `flex_wrap_align_stretch_fits_one_row` | shared |
| YGFlexWrapTest | `wrap_reverse_row_align_content_flex_start` | reverse wrapping |
| YGFlexWrapTest | `wrap_reverse_row_align_content_center` | align-content Center, reverse wrapping |
| YGFlexWrapTest | `wrap_reverse_row_single_line_different_size` | reverse wrapping |
| YGFlexWrapTest | `wrap_reverse_row_align_content_stretch` | align-content Stretch, reverse wrapping |
| YGFlexWrapTest | `wrap_reverse_row_align_content_space_around` | align-content SpaceAround, reverse wrapping |
| YGFlexWrapTest | `wrap_reverse_column_fixed_size` | reverse wrapping |
| YGFlexWrapTest | `wrapped_row_within_align_items_center` | shared |
| YGFlexWrapTest | `wrapped_row_within_align_items_flex_start` | shared |
| YGFlexWrapTest | `wrapped_row_within_align_items_flex_end` | shared |
| YGFlexWrapTest | `wrapped_column_max_height` | align-content Center, margins |
| YGFlexWrapTest | `wrapped_column_max_height_flex` | align-content Center, margins |
| YGFlexWrapTest | `wrap_nodes_with_content_sizing_overflowing_margin` | margins |
| YGFlexWrapTest | `wrap_nodes_with_content_sizing_margin_cross` | margins |
| YGFlexWrapTest | `wrap_with_min_cross_axis` | shared |
| YGFlexWrapTest | `wrap_with_max_cross_axis` | shared |
| YGFlexWrapTest | `nowrap_expands_flexline_box_to_min_cross` | shared |
| YGFlexWrapTest | `wrap_does_not_impose_min_cross_onto_single_flexline` | shared |
| YGFlexWrapTest | `wrap_row_align_self_with_margins_and_offsets` | align-self, margins, out-of-flow or positioned item |
| YGFlexWrapTest | `wrap_reverse_row_align_self_with_margins_and_offsets` | align-self, margins, out-of-flow or positioned item, reverse wrapping |
| YGFlexWrapTest | `wrap_row_align_items_baseline_with_offsets` | baseline alignment, margins, out-of-flow or positioned item |
| YGFlexWrapTest | `wrap_reverse_column_with_margins_and_offsets` | margins, out-of-flow or positioned item, reverse wrapping |
| YGFlexWrapTest | `wrap_reverse_row_with_unequal_padding` | margins, reverse wrapping |
| YGFlexWrapTest | `wrap_row_static_item_ignores_offset` | align-self, out-of-flow or positioned item |
| YGFlexWrapTest | `nowrap_baseline_row_flex_start_item_with_margin` | align-self, baseline alignment, margins, out-of-flow or positioned item |
| YGGapTest | `column_gap_flexible` | shared |
| YGGapTest | `column_gap_inflexible` | shared |
| YGGapTest | `column_gap_mixed_flexible` | shared |
| YGGapTest | `column_gap_child_margins` | margins |
| YGGapTest | `column_row_gap_wrapping` | shared |
| YGGapTest | `column_gap_start_index` | out-of-flow or positioned item |
| YGGapTest | `column_gap_justify_flex_start` | shared |
| YGGapTest | `column_gap_justify_center` | shared |
| YGGapTest | `column_gap_justify_flex_end` | shared |
| YGGapTest | `column_gap_justify_space_between` | shared |
| YGGapTest | `column_gap_justify_space_around` | SpaceAround justification |
| YGGapTest | `column_gap_justify_space_evenly` | SpaceEvenly justification |
| YGGapTest | `column_gap_wrap_align_flex_start` | shared |
| YGGapTest | `column_gap_wrap_align_center` | align-content Center |
| YGGapTest | `column_gap_wrap_align_flex_end` | align-content FlexEnd |
| YGGapTest | `column_gap_wrap_align_space_between` | align-content SpaceBetween |
| YGGapTest | `column_gap_wrap_align_space_around` | align-content SpaceAround |
| YGGapTest | `column_gap_wrap_align_stretch` | align-content Stretch |
| YGGapTest | `column_gap_determines_parent_width` | shared |
| YGGapTest | `row_gap_align_items_stretch` | align-content Stretch |
| YGGapTest | `row_gap_align_items_end` | shared |
| YGGapTest | `row_gap_column_child_margins` | margins |
| YGGapTest | `row_gap_row_wrap_child_margins` | margins |
| YGGapTest | `row_gap_determines_parent_height` | shared |
| YGGapTest | `row_gap_percent_wrapping` | percentage gaps |
| YGGapTest | `row_gap_percent_determines_parent_height` | percentage gaps |
| YGGapTest | `row_gap_percent_wrapping_with_both_content_padding_and_item_padding` | percentage gaps |
| YGGapTest | `row_gap_percent_wrapping_with_both_content_padding` | percentage gaps |
| YGGapTest | `row_gap_percent_wrapping_with_content_margin` | margins, percentage gaps |
| YGGapTest | `row_gap_percent_wrapping_with_content_margin_and_padding` | margins, percentage gaps |
| YGGapTest | `row_gap_percent_wrapping_with_flexible_content` | percentage gaps |
| YGGapTest | `row_gap_percent_wrapping_with_mixed_flexible_content` | percentage gaps |
