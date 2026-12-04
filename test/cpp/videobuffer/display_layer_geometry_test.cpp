// E23: iOS platform preview turns its sample-buffer layer by the clip's display
// rotation and mirror. The placement is checked against the display model
// (rotate the coded picture clockwise, then mirror it, fit it into the view) at
// the coded corners and the centre, for every rotation, mirror and view shape.

#include "preview/DisplayLayerGeometry.h"

#include <algorithm>
#include <cmath>
#include <string>

#include <gtest/gtest.h>

TEST(DisplayLayerGeometry, TurnedLayerShowsTheCodedPictureUpright) {
  using sherpa_onnx::video::preview::PlaceDisplayLayer;
  for (int rot : {0, 90, 180, 270}) {
    for (bool mirror : {false, true}) {
      for (double vw : {300.0, 180.0}) {
        for (double vh : {180.0, 300.0}) {
          for (double cw : {640.0, 360.0}) {
            const double ch = cw == 640.0 ? 360.0 : 640.0;
            SCOPED_TRACE(std::to_string(rot) + (mirror ? "m " : " ") + std::to_string(vw) + "x" +
                         std::to_string(vh) + " coded " + std::to_string(cw) + "x" +
                         std::to_string(ch));
            const auto p = PlaceDisplayLayer(vw, vh, rot, mirror);
            // The layer fits the coded picture (aspect) inside its bounds, centred.
            const double s = std::min(p.boundsWidth / cw, p.boundsHeight / ch);
            const bool quarter = rot == 90 || rot == 270;
            const double uw = quarter ? ch : cw;
            const double uh = quarter ? cw : ch;
            const double s2 = std::min(vw / uw, vh / uh);
            ASSERT_NEAR(s, s2, 1e-9);
            const double pts[5][2] = {{0, 0}, {cw, 0}, {0, ch}, {cw, ch}, {cw / 2, ch / 2}};
            for (const auto& pt : pts) {
              // Layer-local (centre origin), then the layer's transform (y down, clockwise).
              const double x = (pt[0] - cw / 2) * s;
              const double y = (pt[1] - ch / 2) * s;
              const double c = std::cos(p.angleRadians);
              const double sn = std::sin(p.angleRadians);
              double tx = x * c - y * sn;
              const double ty = x * sn + y * c;
              if (p.mirrorHorizontal) tx = -tx;
              // The display model, written independently: rotate clockwise about the
              // picture, mirror the upright picture, fit into the view.
              double u = pt[0];
              double v = pt[1];
              switch (rot) {
                case 90: u = ch - pt[1]; v = pt[0]; break;
                case 180: u = cw - pt[0]; v = ch - pt[1]; break;
                case 270: u = pt[1]; v = cw - pt[0]; break;
                default: break;
              }
              if (mirror) u = uw - u;
              EXPECT_NEAR(tx, (u - uw / 2) * s2, 1e-6);
              EXPECT_NEAR(ty, (v - uh / 2) * s2, 1e-6);
            }
          }
        }
      }
    }
  }
}
