"""Host-only unit tests for GUI fixture directives and execution."""

from __future__ import annotations

import json
import tempfile
import unittest
from contextlib import ExitStack
from pathlib import Path
from unittest.mock import Mock, call, patch

from PIL import Image

from lit_gui_test import (
    BOOT_MENU_DELAY,
    DEFAULT_TIMEOUT,
    FRAME_MISSING,
    FRAME_PRESENT_BEGIN,
    FRAME_PRESENT_END,
    GuiTest,
    GuiTestError,
    SCREEN_SETTLE_DELAY,
    VISUAL_CHECK_TIMEOUT,
    _run_test_locked,
    dump_screen,
    frame_snapshot_indices,
    parse_frame_probe,
    parse_wm_query,
    retain_visual_failure_diagnostics,
    screen_contains_rect,
    send_click,
    wait_for_pointer_target,
    wait_for_frame_advance,
    wait_for_screen_rect,
    wait_for_solid_rect,
    wait_for_solid_rects,
    validate_wm_query_response,
    wm_query_matches,
)


class GuiDirectiveParserTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tempdir = tempfile.TemporaryDirectory()
        self.path = Path(self.tempdir.name)
        Image.new("RGB", (4, 3), (1, 2, 3)).save(self.path / "golden.png")

    def tearDown(self) -> None:
        self.tempdir.cleanup()

    def parse(self, body: str) -> GuiTest:
        fixture = self.path / "fixture.test"
        fixture.write_text(body + "\nEXIT:\n", encoding="utf-8")
        return GuiTest(fixture).parse()

    def test_parses_visual_directives(self) -> None:
        test = self.parse(
            "\n".join(
                (
                    "GUI-VISUAL-TEST:",
                    "GUI-CHECK-SCREEN: golden.png",
                    "GUI-CHECK-RECT: 0 0 1 1 1 2 3",
                    "GUI-CHECK-RECTS: 0 0 1 1 1 2 3; 1 1 1 1 4 5 6",
                    "GUI-CHECK-SCREEN-RECT: golden.png,1,1,2,2",
                    "GUI-CHECK-DIFFERENT: golden.png",
                    "GUI-CHECK-MATCH: golden.png",
                )
            )
        )
        self.assertEqual(test.visual_test_markers, 1)
        self.assertEqual(
            [action for action, _value in test.actions],
            [
                "visual-test",
                "screen",
                "rect",
                "rects",
                "screen-rect",
                "different",
                "match",
            ],
        )

    def test_parses_wm_query_directives(self) -> None:
        test = self.parse(
            "\n".join(
                (
                    'GUI-QUERY: window title="Terminal with spaces" focused=true mapped=true',
                    "GUI-WAIT-QUERY: windows count=2",
                    "GUI-QUERY: cursor x=100 y=200 shape=arrow",
                )
            )
        )
        self.assertEqual(
            test.actions,
            [
                (
                    "wm-query",
                    (
                        "window",
                        {
                            "title": "Terminal with spaces",
                            "focused": True,
                            "mapped": True,
                        },
                    ),
                ),
                ("wm-wait-query", ("windows", {"count": 2})),
                ("wm-query", ("cursor", {"x": 100, "y": 200, "shape": "arrow"})),
            ],
        )

    def test_rejects_invalid_wm_query_directives(self) -> None:
        for directive in (
            "GUI-QUERY: window focused=true",
            "GUI-QUERY: window title=x focused=1",
            "GUI-QUERY: window title=x focused=true focused=false",
            "GUI-QUERY: windows title=x",
            "GUI-QUERY: cursor",
            "GUI-QUERY: unknown x=1",
            "GUI-QUERY: windows count=-1",
            "GUI-QUERY: windows count=",
            "GUI-QUERY: window title=x exists=false focused=true",
            "GUI-QUERY: screen width=4294967296",
            'GUI-QUERY: window title="' + ("x" * 257) + '"',
        ):
            with self.subTest(directive=directive), self.assertRaises(GuiTestError):
                self.parse(directive)

    def test_wm_query_matching_uses_object_identity_and_properties(self) -> None:
        terminal = {
            "id": 4,
            "title": "Terminal",
            "x": 10,
            "y": 20,
            "width": 800,
            "height": 600,
            "stack": 1,
            "focused": True,
            "minimized": False,
            "maximized": False,
            "fullscreen": False,
            "mapped": True,
            "visible": True,
            "mode_pending": False,
            "transition_pending": False,
        }
        self.assertEqual(
            wm_query_matches(
                {"matches": 1, "windows": [terminal]},
                ("window", {"title": "Terminal", "focused": True}),
            ),
            (True, "window matched"),
        )
        self.assertEqual(
            wm_query_matches(
                {"matches": 0, "windows": []},
                ("window", {"title": "Missing", "exists": False}),
            ),
            (True, "found 0 matching windows, expected none"),
        )
        self.assertTrue(wm_query_matches({"count": 2}, ("windows", {"count": 2}))[0])
        self.assertTrue(
            wm_query_matches(
                {"x": 100, "y": 200, "shape": "arrow"}, ("cursor", {"x": 100})
            )[0]
        )

    def test_wm_query_window_selector_rejects_duplicate_matches(self) -> None:
        windows = [
            {"id": 4, "title": "Terminal", "focused": True},
            {"id": 5, "title": "Terminal", "focused": False},
        ]
        self.assertFalse(
            wm_query_matches(
                {"matches": 2, "windows": windows},
                ("window", {"title": "Terminal", "focused": True}),
            )[0]
        )

    def test_wm_query_response_validation_rejects_incomplete_or_inconsistent_data(
        self,
    ) -> None:
        invalid_responses = (
            ("windows", {"count": True}),
            ("windows", {"count": 4294967296}),
            ("screen", {"width": 1024, "height": False}),
            ("screen", {"width": 1 << 32, "height": 768}),
            ("cursor", {"x": 1, "y": 2}),
            ("cursor", {"x": 1, "y": 2, "shape": "invalid"}),
            ("window", {"matches": 1, "windows": [{"id": 4}]}),
            ("window", {"matches": 2, "windows": []}),
        )
        for object_name, response in invalid_responses:
            with self.subTest(object_name=object_name, response=response):
                with self.assertRaises(GuiTestError):
                    validate_wm_query_response(response, object_name)

    def test_wm_query_absence_can_use_both_identity_selectors(self) -> None:
        test = self.parse('GUI-QUERY: window id=4 title="Terminal" exists=false')
        self.assertEqual(
            test.actions,
            [
                (
                    "wm-query",
                    (
                        "window",
                        {
                            "id": 4,
                            "title": "Terminal",
                            "exists": False,
                        },
                    ),
                )
            ],
        )

    def test_wm_query_can_select_an_empty_window_title(self) -> None:
        test = self.parse('GUI-WAIT-QUERY: window title="" mapped=true')
        self.assertEqual(
            test.actions,
            [("wm-wait-query", ("window", {"title": "", "mapped": True}))],
        )

    def test_wm_query_preserves_whitespace_window_titles(self) -> None:
        test = self.parse('GUI-WAIT-QUERY: window title="  " visible=true')
        self.assertEqual(
            test.actions,
            [("wm-wait-query", ("window", {"title": "  ", "visible": True}))],
        )

    def test_dump_screen_requests_png(self) -> None:
        qmp = Mock()

        def capture(execute, arguments):
            self.assertEqual(execute, "screendump")
            self.assertEqual(arguments["format"], "png")
            Image.new("RGB", (2, 1), (4, 5, 6)).save(arguments["filename"])

        qmp.command.side_effect = capture
        screen = dump_screen(qmp)
        self.assertEqual(screen.size, (2, 1))
        self.assertEqual(screen.getpixel((0, 0)), (4, 5, 6))

    def test_rejects_missing_visual_assets(self) -> None:
        for directive in (
            "GUI-CHECK-SCREEN: missing.png",
            "GUI-CHECK-SCREEN-RECT: missing.png,0,0,1,1",
            "GUI-CHECK-DIFFERENT: missing.png",
            "GUI-CHECK-MATCH: missing.png",
        ):
            with self.subTest(directive=directive):
                with self.assertRaises(GuiTestError):
                    self.parse(directive)

    def test_rejects_invalid_visual_geometry(self) -> None:
        for geometry in ("0,0,0,1", "-1,0,1,1", "3,2,2,1", "a,0,1,1"):
            with self.subTest(geometry=geometry):
                with self.assertRaises(GuiTestError):
                    self.parse(f"GUI-CHECK-SCREEN-RECT: golden.png,{geometry}")

    def test_rejects_invalid_anywhere_rectangles(self) -> None:
        for directive in (
            "GUI-CHECK-RECT: anywhere 1 1 1 2",
            "GUI-CHECK-RECT: anywhere 0 1 1 2 3",
            "GUI-CHECK-RECT: anywhere 1 1 256 2 3",
            "GUI-CHECK-SCREEN-RECT: golden.png,3,2,2,1,anywhere",
            "GUI-CHECK-SCREEN-RECT: golden.png,0,0,1,1,elsewhere",
        ):
            with self.subTest(directive=directive):
                with self.assertRaises(GuiTestError):
                    self.parse(directive)

    def test_rejects_invalid_rect_groups(self) -> None:
        for value in (
            "",
            "0 0 1 1 1 2",
            "-1 0 1 1 1 2 3",
            "0 0 0 1 1 2 3",
            "0 0 1 1 256 2 3",
            "0 0 1 1 1 2 3; invalid",
        ):
            with self.subTest(value=value):
                with self.assertRaises(GuiTestError):
                    self.parse(f"GUI-CHECK-RECTS: {value}")

    def test_checks_relocated_rectangles(self) -> None:
        solid = Image.new("RGB", (2, 2), (1, 2, 3))
        crop = solid.copy()
        crop.putdata(((1, 2, 3), (4, 5, 6), (7, 8, 9), (10, 11, 12)))
        reference = Image.new("RGB", (4, 3))
        reference.paste(crop, (1, 1))
        reference.save(self.path / "golden.png")
        for check, fixed, anywhere, pattern in (
            (
                wait_for_solid_rect,
                "GUI-CHECK-RECT: 1 1 2 2 1 2 3",
                "GUI-CHECK-RECT: anywhere 2 2 1 2 3",
                solid,
            ),
            (
                wait_for_screen_rect,
                "GUI-CHECK-SCREEN-RECT: golden.png,1,1,2,2",
                "GUI-CHECK-SCREEN-RECT: golden.png,1,1,2,2,anywhere",
                crop,
            ),
        ):
            with self.subTest(directive=anywhere):
                fixed_value = self.parse(fixed).actions[0][1]
                anywhere_value = self.parse(anywhere).actions[0][1]
                screen = Image.new("RGB", (5, 4))
                screen.paste(pattern, (3, 2))
                partial = screen.copy()
                partial.putpixel((4, 3), (0, 0, 0))
                qmp = Mock()
                with (
                    patch("lit_gui_test.dump_screen", side_effect=(partial, screen)),
                    patch("lit_gui_test.time.sleep") as sleep,
                ):
                    self.assertTrue(check(qmp, anywhere_value, 1))
                    sleep.assert_called_once()
                with (
                    patch("lit_gui_test.dump_screen", return_value=screen),
                    patch("lit_gui_test.time.monotonic", side_effect=(0, 0, 1)),
                    patch("lit_gui_test.time.sleep"),
                ):
                    self.assertFalse(check(qmp, fixed_value, 1))

    def test_solid_rects_must_match_the_same_frame(self) -> None:
        first_rect = (0, 0, 1, 1, 1, 2, 3)
        second_rect = (2, 0, 1, 1, 4, 5, 6)
        first_frame = Image.new("RGB", (3, 1))
        first_frame.putpixel((0, 0), (1, 2, 3))
        second_frame = Image.new("RGB", (3, 1))
        second_frame.putpixel((2, 0), (4, 5, 6))
        qmp = Mock()
        with (
            patch(
                "lit_gui_test.dump_screen",
                side_effect=(first_frame, second_frame),
            ),
            patch("lit_gui_test.time.monotonic", side_effect=(0, 0, 0, 1)),
            patch("lit_gui_test.time.sleep"),
        ):
            self.assertFalse(wait_for_solid_rects(qmp, (first_rect, second_rect), 0.5))

        combined_frame = Image.new("RGB", (3, 1))
        combined_frame.putpixel((0, 0), (1, 2, 3))
        combined_frame.putpixel((2, 0), (4, 5, 6))
        with (
            patch("lit_gui_test.dump_screen", return_value=combined_frame),
            patch("lit_gui_test.time.monotonic", side_effect=(0, 0)),
        ):
            self.assertTrue(wait_for_solid_rects(qmp, (first_rect, second_rect), 0.5))

    def test_rect_search_requires_pixel_alignment_and_screen_bounds(self) -> None:
        screen = Image.new("RGB", (2, 2))
        screen.putdata(((0, 0, 0), (1, 2, 3), (4, 5, 6), (0, 0, 0)))
        wrapping = Image.new("RGB", (2, 1))
        wrapping.putdata(((1, 2, 3), (4, 5, 6)))
        unaligned = Image.new("RGB", (1, 1), (0, 1, 2))
        oversized = Image.new("RGB", (1, 3))
        for pattern in (wrapping, unaligned, oversized):
            self.assertFalse(screen_contains_rect(screen, pattern))
        self.assertTrue(screen_contains_rect(screen, screen))

    def test_click_targets_a_unique_relocated_crop(self) -> None:
        asset = self.path / "golden.png"
        target = self.parse("GUI-CLICK: golden.png,1,1,2,2,-1,0").actions[0][1]
        self.assertEqual(target, (asset, 1, 1, 2, 2, -1, 0))
        self.assertEqual(
            self.parse("GUI-CLICK: golden.png,1,1,2,2").actions[0][1],
            (asset, 1, 1, 2, 2, 1, 1),
        )
        screen = Image.new("RGB", (6, 4))
        screen.paste((1, 2, 3), (3, 1, 5, 3))
        ambiguous = screen.copy()
        ambiguous.paste((1, 2, 3), (0, 0, 2, 2))
        with (
            patch("lit_gui_test.dump_screen", side_effect=(ambiguous, screen)),
            patch("lit_gui_test.time.sleep") as sleep,
        ):
            self.assertEqual(wait_for_pointer_target(Mock(), target, 1), (2, 1))
            sleep.assert_called_once()
        with (
            patch("lit_gui_test.dump_screen", return_value=ambiguous),
            patch("lit_gui_test.time.monotonic", side_effect=(0, 0, 1)),
            patch("lit_gui_test.time.sleep"),
        ):
            with self.assertRaisesRegex(GuiTestError, "multiple matches"):
                wait_for_pointer_target(Mock(), target, 1)

    def test_rejects_invalid_click_directives(self) -> None:
        for directive in (
            "GUI-CLICK: golden.png,0,0,2,2,1",
            "GUI-CLICK: golden.png,0,0,2,2,1,wrong",
            "GUI-CLICK: golden.png,0,0,3,4",
            "GUI-MOUSE-MOVE: 1,1\nGUI-CLICK: golden.png,0,0,1,1",
            "EXPECT-HALT: halted\nGUI-CLICK: golden.png,0,0,1,1",
            "GUI-MOUSE-MOVE: 1,1\nGUI-POINT: golden.png,0,0,1,1",
            "GUI-RIGHT-CLICK: golden.png,0,0,1,1,bad,9",
        ):
            with self.subTest(directive=directive), self.assertRaises(GuiTestError):
                self.parse(directive)

    def test_parses_point_and_right_click(self) -> None:
        for directive, action in (
            ("GUI-POINT", "point"),
            ("GUI-RIGHT-CLICK", "right-click"),
        ):
            with self.subTest(directive=directive):
                self.assertEqual(
                    self.parse(f"{directive}: golden.png,0,0,2,2").actions,
                    [(action, (self.path / "golden.png", 0, 0, 2, 2, 1, 1))],
                )

    def test_click_moves_presses_releases_and_parks(self) -> None:
        qmp = Mock()
        events = Mock()
        with (
            patch("lit_gui_test.send_mouse_position", events.move),
            patch("lit_gui_test.send_mouse_button", events.button),
            patch("lit_gui_test.time.sleep"),
        ):
            send_click(qmp, 9, 6)
        self.assertEqual(
            events.mock_calls,
            [
                call.move(qmp, 9, 6),
                call.button(qmp, "left", True),
                call.button(qmp, "left", False),
                call.move(qmp, 0, 0),
            ],
        )

    def test_right_click_leaves_pointer_at_context_menu(self) -> None:
        qmp = Mock()
        with (
            patch("lit_gui_test.send_mouse_position") as move,
            patch("lit_gui_test.send_mouse_button") as button,
            patch("lit_gui_test.time.sleep"),
        ):
            send_click(qmp, 9, 6, button="right")
        move.assert_called_once_with(qmp, 9, 6)
        self.assertEqual(
            button.call_args_list, [call(qmp, "right", True), call(qmp, "right", False)]
        )

    def test_rejects_visual_marker_arguments(self) -> None:
        with self.assertRaises(GuiTestError):
            self.parse("GUI-VISUAL-TEST: desktop")

    def test_parses_and_validates_serial_wait_file(self) -> None:
        test = self.parse("SERIAL-WAIT-FILE: /tmp/gui.ready")
        self.assertIn(("serial-wait-file", "/tmp/gui.ready"), test.actions)
        for value in ("", "tmp/gui.ready"):
            with self.subTest(value=value):
                with self.assertRaises(GuiTestError):
                    self.parse(f"SERIAL-WAIT-FILE: {value}")

    def test_parses_init_window_manager_baseline(self) -> None:
        test = self.parse("INIT-WM: keep\nGUI-CHECK-RECT: 0 0 1 1 1 2 3")
        self.assertTrue(test.keep_init_wm)
        for body in (
            "INIT-WM: restart",
            "SERIAL: true\nINIT-WM: keep",
            "INIT-WM: keep\nINIT-WM: keep",
            "INIT-WM: keep\nREBUILD-KERNEL: selftest-kmalloc",
        ):
            with self.subTest(body=body):
                with self.assertRaises(GuiTestError):
                    self.parse(body)

    def test_parses_and_validates_wait_frame(self) -> None:
        test = self.parse("GUI-WAIT-FRAME:")
        self.assertIn(("wait-frame", None), test.actions)
        with self.assertRaises(GuiTestError):
            self.parse("GUI-WAIT-FRAME: /tmp/mario-wm.frame")

    def test_parses_and_validates_key_chords(self) -> None:
        test = self.parse("GUI-SEND-KEYS: alt, tab")
        self.assertIn(("send-keys", ("alt", "tab")), test.actions)
        for value in ("", "alt,", "alt, tab-1"):
            with self.subTest(value=value):
                with self.assertRaises(GuiTestError):
                    self.parse(f"GUI-SEND-KEYS: {value}")

    def test_rejects_wait_frame_in_a_halt_fixture(self) -> None:
        with self.assertRaises(GuiTestError):
            self.parse("EXPECT-HALT: expected\nGUI-WAIT-FRAME:")

    def test_waits_for_an_advanced_frame_after_removal(self) -> None:
        values = iter((41, None, 42))
        clock = [0.0]

        def pause(seconds: float) -> None:
            clock[0] += seconds

        self.assertEqual(
            wait_for_frame_advance(
                lambda: next(values), 41, 1.0, now=lambda: clock[0], pause=pause
            ),
            42,
        )

    def test_rejects_malformed_frame_content(self) -> None:
        malformed = f"{FRAME_PRESENT_BEGIN}not-a-number\n{FRAME_PRESENT_END}"
        with self.assertRaises(GuiTestError):
            parse_frame_probe(malformed)

    def test_parses_missing_frame_content(self) -> None:
        self.assertIsNone(parse_frame_probe(FRAME_MISSING))

    def test_ignores_markers_echoed_in_a_present_frame_probe(self) -> None:
        command_echo = f"{FRAME_PRESENT_BEGIN} {FRAME_PRESENT_END} {FRAME_MISSING}"
        output = f"{command_echo}\n{FRAME_PRESENT_BEGIN}42\n{FRAME_PRESENT_END}"
        self.assertEqual(parse_frame_probe(output), 42)

    def test_reports_frame_wait_timeout(self) -> None:
        clock = [0.0]

        def pause(seconds: float) -> None:
            clock[0] += seconds

        with self.assertRaisesRegex(GuiTestError, r"greater than 9.*last value: 9"):
            wait_for_frame_advance(lambda: 9, 9, 0.1, now=lambda: clock[0], pause=pause)

    def test_accepts_marked_and_unmarked_fixtures(self) -> None:
        marked = self.parse(
            "\n".join(
                (
                    "REBUILD-KERNEL: selftest-fb-write-generation",
                    "GUI-VISUAL-TEST:",
                    "GUI-CHECK-MATCH: golden.png",
                )
            )
        )
        raw = self.parse("SERIAL: echo raw-device-test")
        self.assertEqual(marked.visual_test_markers, 1)
        self.assertEqual(raw.visual_test_markers, 0)

    def test_rejects_duplicate_late_and_screenshot_free_markers(self) -> None:
        cases = (
            "\n".join(
                (
                    "GUI-VISUAL-TEST:",
                    "GUI-VISUAL-TEST:",
                    "GUI-CHECK-SCREEN: golden.png",
                )
            ),
            "\n".join(
                (
                    "SERIAL: echo started",
                    "GUI-VISUAL-TEST:",
                    "GUI-CHECK-SCREEN: golden.png",
                )
            ),
            "\n".join(("GUI-VISUAL-TEST:", "SERIAL: echo no-screen")),
        )
        for body in cases:
            with self.subTest(body=body):
                with self.assertRaises(GuiTestError):
                    self.parse(body)

    def test_retains_visual_failure_diagnostics_without_qemu(self) -> None:
        class FakeQmp:
            mouse_buttons = 3

            def command(self, execute: str, arguments=None):
                if execute == "screendump":
                    if arguments.get("format") != "png":
                        raise AssertionError("screendump must request PNG format")
                    Image.new("RGB", (2, 1), (4, 5, 6)).save(arguments["filename"])
                    return {}
                if execute != "query-status":
                    raise AssertionError(f"unexpected QMP command: {execute}")
                return {"status": "running"}

        fixture = self.path / "failure.test"
        fixture.write_text("EXIT:\n", encoding="utf-8")
        diagnostics = retain_visual_failure_diagnostics(
            GuiTest(fixture), FakeQmp(), "serial diagnostic tail", 0, self.path / "out"
        )
        self.assertTrue((diagnostics / "actual.png").is_file())
        self.assertEqual(
            (diagnostics / "serial-tail.txt").read_text(encoding="latin-1"),
            "serial diagnostic tail",
        )
        state = json.loads((diagnostics / "qmp.json").read_text(encoding="utf-8"))
        self.assertEqual(state["query-status"], {"status": "running"})
        self.assertEqual(state["mouse-buttons"], 3)

    def test_caps_all_visual_check_timeouts_without_shortening_serial_waits(
        self,
    ) -> None:
        cases = (
            (None, VISUAL_CHECK_TIMEOUT),
            (120.0, VISUAL_CHECK_TIMEOUT),
            (1.0, 1.0),
        )
        for fixture_timeout, expected_timeout in cases:
            for matched in (True, False):
                with self.subTest(timeout=fixture_timeout, matched=matched):
                    directives = ["INIT-WM: keep", "GUI-VISUAL-TEST:"]
                    if fixture_timeout is not None:
                        directives.append(f"TIMEOUT: {fixture_timeout}")
                    directives.extend(
                        (
                            "SERIAL: true",
                            "SERIAL-WAIT-FILE: /tmp/gui.ready",
                            "GUI-CHECK-SCREEN: golden.png",
                            "GUI-CHECK-RECT: 0 0 1 1 1 2 3",
                            "GUI-CHECK-SCREEN-RECT: golden.png,1,1,2,2",
                            "GUI-CHECK-DIFFERENT: golden.png",
                            "GUI-CHECK-MATCH: golden.png",
                        )
                    )
                    fixture = self.parse("\n".join(directives))
                    with ExitStack() as stack:
                        mocked = {}
                        for name in (
                            "pexpect.spawn",
                            "make_pexpect_raw",
                            "send_line",
                            "expect_prompt",
                            "wait_for_guest_file",
                            "Qmp",
                            "time.sleep",
                            "os.unlink",
                            "retain_visual_failure_diagnostics",
                        ):
                            mocked[name] = stack.enter_context(
                                patch(f"lit_gui_test.{name}")
                            )
                        checks = {}
                        for name in (
                            "wait_for_screen",
                            "wait_for_solid_rect",
                            "wait_for_screen_rect",
                            "wait_for_screen_match",
                        ):
                            checks[name] = stack.enter_context(
                                patch(f"lit_gui_test.{name}", return_value=matched)
                            )
                        child = mocked["pexpect.spawn"].return_value
                        child.before = ""
                        mocked["wait_for_guest_file"].return_value = "ready"
                        failures = _run_test_locked(fixture, "qemu", 0, 1)
                    qmp = mocked["Qmp"].return_value
                    for helper, action_index in (
                        ("wait_for_screen", -5),
                        ("wait_for_solid_rect", -4),
                        ("wait_for_screen_rect", -3),
                    ):
                        checks[helper].assert_called_once_with(
                            qmp, fixture.actions[action_index][1], expected_timeout
                        )
                    checks["wait_for_screen_match"].assert_has_calls(
                        (
                            call(qmp, fixture.actions[-2][1], expected_timeout, False),
                            call(qmp, fixture.actions[-1][1], expected_timeout, True),
                        )
                    )
                    serial_timeout = (
                        DEFAULT_TIMEOUT if fixture_timeout is None else fixture_timeout
                    )
                    mocked["expect_prompt"].assert_any_call(
                        child, serial_timeout, "SERIAL 'true'"
                    )
                    mocked["wait_for_guest_file"].assert_called_once_with(
                        child, "/tmp/gui.ready", serial_timeout
                    )
                    if matched:
                        self.assertEqual(failures, [])
                        mocked["retain_visual_failure_diagnostics"].assert_not_called()
                    else:
                        self.assertEqual(len(failures), 6)
                        for failure in failures[:-1]:
                            self.assertIn(f"after {expected_timeout:.1f}s", failure)
                        mocked["retain_visual_failure_diagnostics"].assert_called_once()
                    child.close.assert_called_once_with(force=True)
                    qmp.close.assert_called_once_with()

    def test_snapshots_frames_only_for_inputs_consumed_by_wait_frame(self) -> None:
        fixture = self.parse(
            "\n".join(
                (
                    "INIT-WM: keep",
                    "GUI-VISUAL-TEST:",
                    "GUI-SEND-KEY: a",
                    "GUI-SEND-KEY: b",
                    "GUI-WAIT-FRAME:",
                    "GUI-CHECK-RECT: 0 0 1 1 1 2 3",
                    "GUI-MOUSE-POSITION: 30,0",
                    "GUI-MOUSE-CLICK: left",
                    "GUI-CHECK-RECT: 0 0 1 1 1 2 3",
                    "GUI-SEND-KEY: f8",
                    "GUI-CHECK-RECT: 0 0 1 1 1 2 3",
                )
            )
        )
        self.assertEqual(frame_snapshot_indices(fixture.actions), {3})
        with ExitStack() as stack:
            mocked = {}
            for name in (
                "pexpect.spawn",
                "make_pexpect_raw",
                "send_line",
                "expect_prompt",
                "Qmp",
                "time.sleep",
                "os.unlink",
                "snapshot_guest_frame_counter",
                "wait_for_frame_advance",
                "send_mouse_position",
                "send_mouse_click",
                "send_key",
                "wait_for_solid_rect",
            ):
                mocked[name] = stack.enter_context(patch(f"lit_gui_test.{name}"))
            mocked["snapshot_guest_frame_counter"].return_value = 10
            mocked["wait_for_frame_advance"].return_value = 11
            mocked["send_mouse_click"].return_value = 12
            mocked["wait_for_solid_rect"].return_value = True
            failures = _run_test_locked(fixture, "qemu", 0, 1)
        self.assertEqual(failures, [])
        mocked["snapshot_guest_frame_counter"].assert_called_once()
        # BOOT_MENU_DELAY once, plus SCREEN_SETTLE_DELAY once for the unsynced GUI-SEND-KEY check.
        self.assertEqual(
            mocked["time.sleep"].call_args_list,
            [call(BOOT_MENU_DELAY), call(SCREEN_SETTLE_DELAY)],
        )

    def test_rejects_wait_frame_without_preceding_input_at_runtime(self) -> None:
        fixture = self.parse("INIT-WM: keep\nGUI-WAIT-FRAME:")
        with ExitStack() as stack:
            for name in (
                "pexpect.spawn",
                "make_pexpect_raw",
                "send_line",
                "expect_prompt",
                "Qmp",
                "time.sleep",
                "os.unlink",
            ):
                stack.enter_context(patch(f"lit_gui_test.{name}"))
            with self.assertRaisesRegex(GuiTestError, "preceding GUI input action"):
                _run_test_locked(fixture, "qemu", 0, 1)


if __name__ == "__main__":
    unittest.main()
