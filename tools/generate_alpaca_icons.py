"""Draw Alpha Experiments icon concepts and export PNG and Windows ICO files."""

import argparse
import struct
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont


SIZE = 256
SCALE = 3
SILVER = "#bacbd4"
TEAL = "#48eed3"
EDGE = "#0b1923"
ICO_SIZES = (16, 24, 32, 48, 64, 128, 256)


def scaled(coordinates):
    return tuple(int(value * SCALE) for value in coordinates)


def points(coordinates):
    return [scaled(point) for point in coordinates]


def polygon(draw, coordinates, color):
    draw.polygon(points(coordinates), fill=color)


def line(draw, coordinates, color, width=2):
    draw.line(points(coordinates), fill=color, width=width * SCALE, joint="curve")


def ellipse(draw, bounds, color):
    draw.ellipse(scaled(bounds), fill=color)


def gradient(image, outline, stops):
    mask = Image.new("L", image.size)
    polygon(ImageDraw.Draw(mask), outline, 255)
    layer = Image.new("RGB", image.size)
    draw = ImageDraw.Draw(layer)
    for (y0, color0), (y1, color1) in zip(stops, stops[1:]):
        start, end = y0 * SCALE, y1 * SCALE
        for y in range(start, end + 1):
            t = (y - start) / (end - start)
            color = tuple(round(a + (b - a) * t) for a, b in zip(color0, color1))
            draw.line((0, y, image.width, y), fill=color)
    image.paste(layer, (0, 0), mask)


def shield(image, draw):
    gradient(image, [(128, 8), (239, 40), (228, 149), (207, 192), (128, 248),
                     (49, 192), (28, 149), (17, 40)],
             [(0, (212, 227, 232)), (62, (117, 146, 163)), (125, (62, 86, 104)),
              (164, (131, 154, 167)), (255, (44, 65, 78))])
    polygon(draw, [(128, 20), (227, 49), (216, 146), (197, 184), (128, 233),
                   (59, 184), (40, 146), (29, 49)], EDGE)
    gradient(image, [(128, 28), (219, 55), (208, 143), (191, 179), (128, 224),
                     (65, 179), (48, 143), (37, 55)],
             [(0, (12, 24, 38)), (139, (13, 38, 50)), (255, (6, 16, 25))])
    line(draw, [(23, 43), (128, 13), (233, 43)], "#e3eff2", 2)
    line(draw, [(55, 188), (128, 241), (201, 188)], "#829dab", 2)
    line(draw, [(70, 186), (128, 228), (186, 186)], "#22515a", 2)


def spark(draw, x, y, radius, color):
    polygon(draw, [(x, y - radius), (x + 2, y - 2), (x + radius, y),
                   (x + 2, y + 2), (x, y + radius), (x - 2, y + 2),
                   (x - radius, y), (x - 2, y - 2)], color)


def candle(draw, x, high, low, top, bottom, width, color, outline=False):
    left, right = x - width // 2, x + width // 2
    if outline:
        line(draw, [(x, high - 2), (x, low + 2)], EDGE, 8)
        draw.rectangle(scaled((left - 2, top - 2, right + 2, bottom + 2)), fill=EDGE)
    line(draw, [(x, high), (x, low)], color, 4)
    draw.rectangle(scaled((left, top, right, bottom)), fill=color)
    line(draw, [(left + 3, top + 3), (right - 3, top + 3)], "#c5ffed", 1)


def visor_face(image, draw):
    armor = [(72, 83), (92, 62), (114, 54), (117, 43), (139, 43), (142, 54),
             (164, 62), (184, 83), (194, 122), (185, 149), (158, 165), (98, 165),
             (71, 149), (62, 122)]
    gradient(image, armor, [(0, (218, 234, 241)), (74, (158, 178, 191)),
                            (120, (67, 93, 114)), (180, (124, 149, 161))])
    polygon(draw, [(74, 85), (100, 63), (92, 113), (71, 123)], "#627b8e")
    polygon(draw, [(182, 85), (156, 63), (164, 113), (185, 123)], "#405d73")
    polygon(draw, [(117, 47), (139, 47), (145, 105), (111, 105)], "#c3d4dc")
    line(draw, [(117, 48), (111, 103)], "#ecf5f6", 2)
    polygon(draw, [(74, 109), (103, 115), (153, 115), (182, 109), (174, 139),
                   (149, 150), (107, 150), (82, 139)], EDGE)
    polygon(draw, [(81, 116), (105, 122), (151, 122), (175, 116), (170, 130),
                   (148, 138), (108, 138), (86, 130)], TEAL)
    line(draw, [(86, 119), (107, 125), (149, 125), (170, 119)], "#c0fff0", 2)
    line(draw, [(80, 142), (100, 155)], SILVER, 3)
    line(draw, [(176, 142), (156, 155)], SILVER, 3)


def visor(image, draw):
    visor_face(image, draw)
    candle(draw, 106, 181, 203, 185, 198, 12, "#74adba")
    candle(draw, 128, 175, 208, 181, 198, 12, "#80dcca")
    candle(draw, 150, 166, 197, 172, 187, 12, TEAL)
    spark(draw, 196, 72, 8, SILVER)


def classic_face(image, draw):
    visor_face(image, draw)
    candle(draw, 95, 181, 218, 190, 210, 20, "#8faebd", outline=True)
    candle(draw, 128, 179, 212, 187, 202, 20, "#86daca", outline=True)
    candle(draw, 161, 172, 204, 179, 194, 20, TEAL, outline=True)


def chart_jaw(image, draw):
    polygon(draw, [(78, 132), (178, 132), (173, 179), (156, 197), (100, 197), (83, 179)], EDGE)
    polygon(draw, [(83, 144), (173, 144), (167, 177), (153, 192), (103, 192), (89, 177)], "#8ca7b8")
    polygon(draw, [(90, 149), (166, 149), (162, 173), (150, 187), (106, 187), (94, 173)], EDGE)
    visor_face(image, draw)
    candle(draw, 106, 165, 182, 170, 178, 12, "#8faebd")
    candle(draw, 128, 158, 181, 164, 176, 12, "#86daca")
    candle(draw, 150, 153, 177, 159, 169, 12, TEAL)


def side_chart(draw):
    candle(draw, 170, 142, 188, 156, 178, 16, "#8faebd", outline=True)
    candle(draw, 197, 120, 168, 133, 155, 16, "#86daca", outline=True)
    candle(draw, 224, 94, 149, 108, 133, 16, TEAL, outline=True)


def side_signal(image, draw):
    head = Image.new("RGBA", image.size)
    visor_face(head, ImageDraw.Draw(head))
    image.alpha_composite(head, dest=scaled((-42, 24)))
    side_chart(draw)


def side_chrome(image, draw):
    gradient(image, [(23, 107), (35, 83), (54, 69), (73, 65), (80, 54),
                     (95, 54), (102, 65), (121, 69), (140, 83), (152, 107),
                     (147, 150), (128, 179), (110, 194), (65, 194), (47, 179), (28, 150)],
             [(50, (198, 216, 224)), (78, (237, 246, 248)), (114, (122, 148, 167)),
              (146, (71, 98, 119)), (174, (171, 193, 201)), (200, (81, 110, 129))])
    polygon(draw, [(84, 57), (93, 57), (99, 107), (77, 107)], "#d9e8ed")
    polygon(draw, [(86, 57), (93, 57), (99, 107), (88, 105)], "#879fae")
    line(draw, [(31, 105), (41, 87), (65, 74), (75, 72)], "#f0fbff", 2)
    line(draw, [(144, 105), (134, 87), (110, 74), (100, 72)], "#bacfd9", 2)
    polygon(draw, [(31, 107), (56, 113), (119, 113), (144, 107), (138, 133),
                   (116, 143), (59, 143), (37, 133)], EDGE)
    line(draw, [(39, 121), (60, 127), (115, 127), (136, 121)], "#863442", 5)
    line(draw, [(65, 127), (101, 127)], "#ff5268", 5)
    line(draw, [(75, 126), (91, 126)], "#ffd1d6", 2)
    polygon(draw, [(34, 141), (58, 151), (69, 179), (63, 184), (48, 171)], "#8caab9")
    polygon(draw, [(141, 141), (117, 151), (106, 179), (112, 184), (127, 171)], "#8caab9")
    polygon(draw, [(65, 152), (110, 152), (108, 176), (101, 185), (74, 185), (67, 176)], EDGE)
    for y, left in ((159, 70), (167, 73), (175, 76)):
        line(draw, [(left, y), (175 - left, y)], "#9eb8c6", 3)
    side_chart(draw)


def side_graphite(image, draw):
    gradient(image, [(19, 116), (37, 87), (67, 77), (77, 62), (100, 62),
                     (110, 77), (139, 87), (157, 116), (151, 153), (136, 183),
                     (111, 190), (100, 181), (77, 181), (66, 190), (40, 183), (25, 153)],
             [(60, (134, 165, 182)), (104, (66, 92, 110)), (142, (40, 57, 72)),
              (177, (87, 119, 137)), (193, (53, 76, 92))])
    polygon(draw, [(74, 79), (82, 67), (94, 67), (102, 79), (105, 107), (71, 107)], "#a0bdcb")
    polygon(draw, [(88, 67), (94, 67), (102, 79), (105, 107), (88, 107)], "#63879b")
    line(draw, [(26, 115), (42, 92), (64, 84)], "#bdd5df", 3)
    line(draw, [(150, 115), (135, 92), (113, 84)], "#bdd5df", 3)
    polygon(draw, [(29, 113), (54, 107), (65, 114), (112, 114), (123, 107),
                   (147, 113), (141, 141), (115, 148), (61, 148), (35, 141)], "#091721")
    line(draw, [(39, 121), (58, 124), (68, 130), (109, 130), (119, 124), (137, 121)], "#2d9291", 5)
    line(draw, [(63, 127), (69, 130), (108, 130), (114, 127)], TEAL, 5)
    line(draw, [(80, 129), (97, 129)], "#cdfff3", 2)
    polygon(draw, [(36, 148), (57, 155), (66, 179), (46, 176)], "#a9c1cd")
    polygon(draw, [(140, 148), (120, 155), (111, 179), (130, 176)], "#a9c1cd")
    polygon(draw, [(64, 155), (113, 155), (106, 173), (71, 173)], EDGE)
    for x in (78, 88, 98):
        line(draw, [(x, 159), (x, 168)], "#7798ab", 3)
    side_chart(draw)


def side_profile(image, draw):
    gradient(image, [(26, 104), (42, 79), (70, 64), (109, 65), (132, 79),
                     (141, 103), (155, 114), (154, 139), (144, 147), (138, 170),
                     (126, 187), (99, 196), (76, 184), (48, 172), (31, 148)],
             [(60, (207, 223, 231)), (90, (156, 181, 194)), (131, (70, 98, 117)),
              (169, (150, 178, 191)), (200, (69, 98, 115))])
    polygon(draw, [(37, 107), (51, 85), (79, 70), (114, 73), (130, 87),
                   (95, 85), (71, 97), (57, 114)], "#c5dbe4")
    polygon(draw, [(94, 86), (130, 88), (143, 108), (103, 107), (79, 117), (68, 108)], "#7c9daf")
    polygon(draw, [(68, 111), (104, 107), (150, 111), (155, 115), (152, 133),
                   (131, 142), (105, 139), (82, 145)], EDGE)
    line(draw, [(83, 125), (108, 120), (151, 121)], "#92604c", 5)
    line(draw, [(117, 120), (150, 121)], "#ffab65", 5)
    line(draw, [(130, 120), (144, 120)], "#fff0cc", 2)
    ellipse(draw, (35, 107, 78, 155), EDGE)
    ellipse(draw, (40, 113, 72, 149), "#a4bfcd")
    ellipse(draw, (46, 120, 66, 142), "#52778d")
    polygon(draw, [(74, 150), (103, 143), (130, 147), (143, 140), (135, 167),
                   (111, 182), (96, 181), (75, 165)], "#b2c9d3")
    polygon(draw, [(102, 153), (133, 148), (127, 167), (109, 175), (100, 166)], EDGE)
    line(draw, [(106, 157), (129, 152)], "#83a2b3", 3)
    line(draw, [(107, 164), (125, 159)], "#83a2b3", 3)
    side_chart(draw)


def spire_head(image, draw):
    gradient(image, [(23, 111), (35, 86), (58, 68), (76, 63), (81, 43), (94, 46),
                     (100, 63), (122, 73), (141, 92), (152, 111), (147, 146),
                     (131, 167), (124, 192), (105, 204), (70, 204), (51, 192), (44, 167), (28, 146)],
             [(40, (214, 232, 240)), (81, (141, 167, 185)), (108, (220, 235, 240)),
              (146, (66, 94, 111)), (178, (179, 202, 211)), (205, (73, 105, 124))])
    polygon(draw, [(35, 96), (58, 73), (76, 67), (67, 99)], "#9ebdce")
    polygon(draw, [(100, 66), (121, 77), (140, 99), (105, 96)], "#6c8fa3")
    polygon(draw, [(82, 45), (94, 48), (105, 99), (89, 110), (71, 98)], "#c5dce7")
    polygon(draw, [(82, 45), (87, 47), (88, 103), (76, 98)], "#f0fcff")
    polygon(draw, [(31, 112), (61, 103), (82, 110), (103, 107), (144, 113),
                   (138, 138), (112, 140), (90, 135), (65, 141), (37, 137)], "#07121b")
    line(draw, [(38, 121), (66, 117), (93, 122), (137, 122)], "#62323f", 3)
    ellipse(draw, (79, 115, 106, 129), "#7c3442")
    line(draw, [(84, 122), (101, 122)], "#ff4259", 7)
    line(draw, [(89, 121), (96, 121)], "#ffd1d6", 3)
    polygon(draw, [(35, 144), (61, 151), (55, 186), (47, 171)], "#b2c9d6")
    polygon(draw, [(140, 144), (115, 151), (121, 186), (129, 171)], "#8caebf")
    polygon(draw, [(68, 151), (106, 151), (115, 188), (103, 197),
                   (73, 197), (61, 188)], EDGE)
    for y in (160, 170, 180, 190):
        line(draw, [(71, y), (86, y - 3), (105, y + 1)], "#8ba9ba", 3)


def side_spire(image, draw):
    spire_head(image, draw)
    side_chart(draw)


def side_relay(image, draw):
    gradient(image, [(20, 110), (39, 80), (64, 73), (73, 54), (100, 54),
                     (111, 73), (137, 81), (154, 111), (149, 151), (130, 168),
                     (122, 195), (88, 205), (54, 195), (46, 168), (26, 151)],
             [(52, (181, 207, 219)), (93, (105, 142, 164)), (124, (58, 87, 108)),
              (166, (142, 169, 185)), (207, (54, 85, 102))])
    polygon(draw, [(76, 59), (98, 59), (107, 85), (89, 101), (68, 85)], "#a8c6d6")
    line(draw, [(75, 82), (81, 64), (94, 64)], "#e7f5fa", 3)
    line(draw, [(28, 108), (43, 85), (62, 79)], "#abcbd9", 3)
    line(draw, [(146, 108), (133, 86), (112, 80)], "#abcbd9", 3)
    polygon(draw, [(28, 112), (53, 101), (123, 101), (146, 112), (141, 137),
                   (117, 146), (59, 146), (34, 137)], "#08151f")
    line(draw, [(37, 120), (56, 112), (120, 112), (138, 120)], "#297e83", 4)
    ellipse(draw, (103, 105, 126, 121), "#287e83")
    line(draw, [(106, 112), (122, 112)], TEAL, 7)
    line(draw, [(112, 111), (117, 111)], "#dbfff7", 3)
    for x in (54, 97):
        polygon(draw, [(x, 153), (x + 25, 153), (x + 22, 185), (x + 8, 189)], EDGE)
        for y in (160, 169, 178):
            line(draw, [(x + 9, y + 2), (x + 18, y - 2)], "#99bacb", 3)
    polygon(draw, [(82, 154), (94, 154), (97, 183), (88, 194), (80, 183)], "#c2d8df")
    side_chart(draw)


def vanguard(image, draw):
    gradient(image, [(57, 87), (81, 61), (110, 50), (116, 35), (140, 35), (146, 50),
                     (175, 61), (199, 87), (201, 139), (179, 163), (164, 183),
                     (128, 201), (92, 183), (77, 163), (55, 139)],
             [(30, (232, 240, 243)), (86, (165, 185, 197)), (132, (70, 97, 115)),
              (175, (161, 185, 197)), (210, (67, 92, 108))])
    polygon(draw, [(83, 66), (106, 56), (99, 101), (73, 111), (66, 94)], "#566f82")
    polygon(draw, [(173, 66), (150, 56), (157, 101), (183, 111), (190, 94)], "#425f73")
    polygon(draw, [(120, 41), (136, 41), (148, 94), (128, 104), (108, 94)], "#dceaf0")
    polygon(draw, [(128, 41), (136, 41), (148, 94), (128, 104)], "#8ca7b8")
    polygon(draw, [(64, 102), (104, 111), (128, 110), (152, 111), (192, 102), (180, 135),
                   (154, 149), (128, 142), (102, 149), (76, 135)], EDGE)
    polygon(draw, [(72, 111), (105, 120), (151, 120), (184, 111), (176, 129),
                   (151, 139), (105, 139), (80, 129)], TEAL)
    line(draw, [(79, 116), (105, 123), (151, 123), (177, 116)], "#befff2", 2)
    polygon(draw, [(66, 139), (92, 151), (101, 169), (94, 178), (79, 157)], "#9eb5c3")
    polygon(draw, [(190, 139), (164, 151), (155, 169), (162, 178), (177, 157)], "#9eb5c3")
    polygon(draw, [(98, 154), (128, 146), (158, 154), (151, 178), (128, 192), (105, 178)], EDGE)
    candle(draw, 113, 164, 179, 168, 176, 8, "#7ca8b5")
    candle(draw, 128, 157, 180, 164, 173, 8, "#80dcca")
    candle(draw, 143, 151, 173, 156, 166, 8, TEAL)


def night_ops(image, draw):
    gradient(image, [(58, 94), (77, 64), (104, 54), (152, 54), (179, 64), (198, 94),
                     (193, 154), (172, 185), (128, 205), (84, 185), (63, 154)],
             [(50, (154, 178, 191)), (87, (88, 112, 130)), (116, (60, 81, 99)),
              (179, (37, 57, 72)), (207, (107, 134, 152))])
    line(draw, [(60, 95), (79, 66), (104, 57), (152, 57), (177, 66), (196, 95)], SILVER, 3)
    polygon(draw, [(75, 97), (91, 76), (165, 76), (181, 97), (176, 151), (156, 176),
                   (128, 188), (100, 176), (80, 151)], "#091721")
    for y in (108, 126, 144):
        line(draw, [(89, y), (167, y)], "#244050")
    candle(draw, 101, 116, 156, 129, 144, 13, "#86aabb")
    candle(draw, 128, 106, 151, 115, 137, 13, "#88dece")
    candle(draw, 155, 93, 137, 104, 125, 13, TEAL)
    line(draw, [(96, 165), (128, 177), (160, 165)], "#44c9bd", 4)
    line(draw, [(70, 118), (73, 143)], "#88a5b5", 4)
    line(draw, [(186, 118), (183, 143)], "#88a5b5", 4)


def flight(image, draw):
    wings = [(25, 79), (69, 104), (93, 80), (163, 80), (187, 104), (231, 79),
             (217, 124), (195, 140), (168, 177), (128, 207), (88, 177),
             (61, 140), (39, 124)]
    gradient(image, wings, [(75, (224, 237, 241)), (115, (127, 157, 175)),
                            (152, (66, 99, 122)), (175, (126, 156, 172)), (215, (51, 77, 95))])
    polygon(draw, [(31, 88), (72, 114), (88, 147), (48, 121)], "#69899e")
    polygon(draw, [(225, 88), (184, 114), (168, 147), (208, 121)], "#69899e")
    line(draw, [(30, 87), (72, 113), (83, 136)], "#dbe9ef", 3)
    line(draw, [(226, 87), (184, 113), (173, 136)], "#dbe9ef", 3)
    polygon(draw, [(76, 112), (99, 74), (112, 69), (128, 49), (144, 69), (157, 74),
                   (180, 112), (167, 158), (150, 182), (128, 190), (106, 182), (89, 158)], EDGE)
    polygon(draw, [(83, 112), (104, 78), (128, 58), (152, 78), (173, 112),
                   (157, 134), (99, 134)], "#a8c1cf")
    polygon(draw, [(128, 58), (152, 78), (173, 112), (145, 120), (136, 96)], "#608397")
    polygon(draw, [(90, 117), (128, 108), (166, 117), (156, 140), (128, 156), (100, 140)], EDGE)
    polygon(draw, [(97, 121), (128, 115), (159, 121), (151, 135), (128, 147), (105, 135)], TEAL)
    line(draw, [(101, 123), (128, 118), (155, 123)], "#d2fff3", 2)
    line(draw, [(114, 166), (128, 174), (142, 166)], SILVER, 5)
    spark(draw, 192, 64, 9, "#c7fff2")


def signal(_image, draw):
    for y in (85, 110, 135, 160, 185):
        line(draw, [(59 if y < 161 else 79, y), (197 if y < 161 else 177, y)], "#20404e")
    line(draw, [(74, 108), (74, 73), (103, 73)], SILVER, 4)
    line(draw, [(153, 185), (182, 185), (182, 149)], SILVER, 4)
    candle(draw, 90, 126, 176, 140, 164, 22, "#8faebd")
    candle(draw, 128, 103, 167, 120, 147, 22, "#86daca")
    candle(draw, 166, 76, 146, 91, 126, 22, TEAL)
    spark(draw, 128, 198, 10, "#82c5c9")


def orbit(image, draw):
    track = Image.new("RGBA", image.size)
    track_draw = ImageDraw.Draw(track)
    track_draw.ellipse(scaled((53, 105, 203, 156)), outline="#46939b", width=3 * SCALE)
    track = track.rotate(34, Image.Resampling.BICUBIC, center=scaled((128, 130)))
    image.alpha_composite(track)
    draw.ellipse(scaled((83, 95, 144, 168)), outline=EDGE, width=22 * SCALE)
    line(draw, [(169, 92), (132, 153), (119, 165), (106, 169)], EDGE, 22)
    line(draw, [(136, 130), (155, 166), (172, 170)], EDGE, 22)
    draw.ellipse(scaled((83, 95, 144, 168)), outline=SILVER, width=12 * SCALE)
    line(draw, [(169, 92), (132, 153), (119, 165), (106, 169)], TEAL, 12)
    line(draw, [(136, 130), (155, 166), (172, 170)], TEAL, 12)
    spark(draw, 187, 76, 13, "#ccfff3")
    ellipse(draw, (67, 167, 75, 175), "#7ddbcc")


CONCEPTS = {
    "visor": (visor, "01  MARKET VISOR", "Original: armored helm + candles"),
    "signal": (signal, "02  SIGNAL SHIELD", "Three candles in a silver crest"),
    "orbit": (orbit, "03  ORBITAL ALPHA", "Alpha glyph with an orbital path"),
    "vanguard": (vanguard, "01A  VANGUARD", "Heavy chrome armor + chin candles"),
    "night-ops": (night_ops, "01B  NIGHT OPS", "Graphite helm + market HUD"),
    "flight": (flight, "01C  FLIGHT VISOR", "Swept wings + a bright V-shaped visor"),
    "classic-face": (classic_face, "A  CLASSIC FACE", "Original robot with candles below"),
    "chart-jaw": (chart_jaw, "B  CHART JAW", "Candles set into the robot's chin"),
    "side-signal": (side_signal, "C  SIDE SIGNAL", "Wide layout with candles to the right"),
    "side-chrome": (side_chrome, "C1  CHROME SCAN", "Polished armor and a red scanner"),
    "side-graphite": (side_graphite, "C2  GRAPHITE SCAN", "Angular armor and a teal scanner"),
    "side-profile": (side_profile, "C3  TRACKER", "Turned toward the candles"),
    "side-spire": (side_spire, "C4  SPIRE", "Tall crest, red scanner, vented jaw"),
    "side-relay": (side_relay, "C5  RELAY", "Teal scanner and split cheek vents"),
    "spire-head": (spire_head, "SPIRE", "Armored head without candles"),
}
VISOR_SERIES = ("visor", "vanguard", "night-ops", "flight")
FACE_SERIES = ("classic-face", "chart-jaw", "side-signal")
SIDE_SERIES = ("side-signal", "side-chrome", "side-graphite", "side-profile")
CREST_SERIES = ("side-chrome", "side-spire", "side-relay")


def render(name):
    image = Image.new("RGBA", (SIZE * SCALE, SIZE * SCALE))
    draw = ImageDraw.Draw(image)
    framed = name not in FACE_SERIES + SIDE_SERIES + CREST_SERIES + ("spire-head",)
    if framed:
        shield(image, draw)
    CONCEPTS[name][0](image, draw)
    if framed:
        return image.resize((SIZE, SIZE), Image.Resampling.LANCZOS)
    art = image.crop(image.getchannel("A").getbbox())
    ratio = 220 / max(art.size)
    art = art.resize((round(art.width * ratio), round(art.height * ratio)), Image.Resampling.LANCZOS)
    icon = Image.new("RGBA", (SIZE, SIZE))
    icon.paste(art, ((SIZE - art.width) // 2, (SIZE - art.height) // 2))
    return icon


def contact_sheet(icons, subtitle, light_sample=False):
    columns = 2 if len(icons) == 4 else 3
    rows = (len(icons) + columns - 1) // columns
    sheet = Image.new("RGB", (34 + 294 * columns, 86 + 284 * rows), "#0b121c")
    draw = ImageDraw.Draw(sheet)
    title_font = ImageFont.load_default(size=23)
    label_font = ImageFont.load_default(size=16)
    detail_font = ImageFont.load_default(size=14)
    draw.text((24, 17), "ALPHA EXPERIMENTS / ALPACA", fill="#f1f7fa", font=title_font)
    draw.text((24, 47), subtitle, fill="#92a9b7", font=detail_font)
    for index, (name, image) in enumerate(icons.items()):
        x = 24 + 294 * (index % columns)
        y = 79 + 284 * (index // columns)
        draw.rounded_rectangle((x, y, x + 278, y + 268), radius=13, fill="#121e2a", outline="#2c3d4c")
        large = image.resize((176, 176), Image.Resampling.LANCZOS)
        small = image.resize((32, 32), Image.Resampling.LANCZOS)
        _, label, detail = CONCEPTS[name]
        sheet.paste(large, (x + 51, y + 12), large)
        draw.text((x + 17, y + 198), label, fill="#a2f5e5", font=label_font)
        draw.text((x + 17, y + 229), detail, fill="#bccbd4", font=detail_font)
        if light_sample:
            draw.rounded_rectangle((x + 181, y + 191, x + 221, y + 231), radius=7, fill="#dfe8ed")
            sheet.paste(small, (x + 185, y + 195), small)
        draw.rounded_rectangle((x + 224, y + 191, x + 264, y + 231), radius=7, fill="#0b121c")
        sheet.paste(small, (x + 228, y + 195), small)
    return sheet


def save_window_icon(icon, path):
    size = 128
    pixels = icon.resize((size, size), Image.Resampling.LANCZOS).tobytes("raw", "BGRA")
    # BMP v4 explicitly names the alpha mask; Windows' WIC ignores it in a plain BMP.
    dib = struct.pack("<IiiHHIIiiII", 108, size, -size, 1, 32, 3, len(pixels), 0, 0, 0, 0)
    dib += struct.pack("<5I", 0xFF0000, 0xFF00, 0xFF, 0xFF000000, 0x73524742) + bytes(48)
    path.write_bytes(struct.pack("<2sIHHI", b"BM", 14 + len(dib) + len(pixels), 0, 0, 14 + len(dib)) + dib + pixels)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True, help="Directory for the generated artwork")
    selection = parser.add_mutually_exclusive_group()
    selection.add_argument("--app-icon", action="store_true", help="Generate the selected app's build assets")
    selection.add_argument("--variant", choices=CONCEPTS, help="Generate only this concept")
    selection.add_argument("--visor-series", action="store_true", help="Generate Market Visor and its three variants")
    selection.add_argument("--face-series", action="store_true", help="Generate three shieldless Market Visor variants")
    selection.add_argument("--side-series", action="store_true", help="Generate Side Signal and three scanner variants")
    selection.add_argument("--crest-series", action="store_true", help="Compare Chrome Scan, Spire, and Relay")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    ico_sizes = [(size, size) for size in ICO_SIZES]
    if args.app_icon:
        icon = render("spire-head")
        icon.save(args.out / "alpaca.ico", sizes=ico_sizes)
        save_window_icon(icon, args.out / "alpaca-icon.bmp")
        return
    if args.variant:
        names = (args.variant,)
    elif args.crest_series:
        names, filename, subtitle = CREST_SERIES, "alpaca-crest-variations.png", "Side Signal / armored heads"
    elif args.side_series:
        names, filename, subtitle = SIDE_SERIES, "alpaca-side-variations.png", "Side Signal / retro scanner studies"
    elif args.face_series:
        names, filename, subtitle = FACE_SERIES, "alpaca-face-variations.png", "Market Visor / no shield"
    elif args.visor_series:
        names, filename, subtitle = VISOR_SERIES, "alpaca-visor-variations.png", "Market Visor variations"
    else:
        names, filename, subtitle = ("visor", "signal", "orbit"), "alpaca-icon-concepts.png", "Desktop icon concepts"
    icons = {}
    for name in names:
        image = render(name)
        icons[name] = image
        path = args.out / f"alpaca-{name}"
        image.save(path.with_suffix(".png"))
        image.save(path.with_suffix(".ico"), sizes=ico_sizes)
    if not args.variant:
        contact_sheet(icons, subtitle, light_sample=args.face_series or args.side_series or args.crest_series).save(
            args.out / filename
        )


if __name__ == "__main__":
    main()
