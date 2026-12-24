#include "MeshUvUnwrap.h"

#include <Eigen/Sparse>

#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>
#include <set>

namespace Phantom::MeshEdit {

	namespace {
		constexpr double kPi = 3.14159265358979323846;
		constexpr double kUvEqual = 1e-6;

		bool fail(std::string* error, const std::string& message) {
			if (error) *error = message;
			return false;
		}

		using Vec2 = std::array<double, 2>;
		using Vec3 = std::array<double, 3>;
		Vec3 sub(const Vec3& a, const Vec3& b) { return { a[0] - b[0], a[1] - b[1], a[2] - b[2] }; }
		double dot(const Vec3& a, const Vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
		double cross2(const Vec2& a, const Vec2& b, const Vec2& c) { return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]); }

		std::map<uint32_t, Vec3> positionsOf(const EditableMesh& mesh) {
			std::map<uint32_t, Vec3> out;
			for (const auto& v : mesh.vertices) out[v.id] = { v.pos[0], v.pos[1], v.pos[2] };
			return out;
		}

		std::map<uint32_t, size_t> faceIndexOf(const EditableMesh& mesh) {
			std::map<uint32_t, size_t> out;
			for (size_t i = 0; i < mesh.faces.size(); ++i) out[mesh.faces[i].id] = i;
			return out;
		}

		bool checkFaces(const std::map<uint32_t, size_t>& index, const std::vector<uint32_t>& faceIds, std::string* error) {
			if (faceIds.empty()) return fail(error, "no faces selected");
			for (uint32_t id : faceIds)
				if (!index.count(id)) return fail(error, "face " + std::to_string(id) + " does not exist");
			return true;
		}

		bool checkMargin(float margin, std::string* error) {
			if (!std::isfinite(margin) || margin < 0.f || margin > 0.25f) return fail(error, "the margin must be between 0 and 0.25");
			return true;
		}

		// An island being placed: the corners of its faces (mesh.faces index, corner) and their flat coordinates.
		struct Island {
			std::vector<std::pair<size_t, size_t>> corners;
			std::vector<Vec2> uv;              // parallel to corners
			std::vector<size_t> faces;         // mesh.faces indices; a face's corners are consecutive in `corners`
		};

		Island makeIsland(const EditableMesh& mesh, const std::vector<size_t>& faces) {
			Island island;
			island.faces = faces;
			for (size_t f : faces)
				for (size_t c = 0; c < mesh.faces[f].loop.size(); ++c) {
					island.corners.push_back({ f, c });
					island.uv.push_back({ mesh.faces[f].loop[c].uv[0], mesh.faces[f].loop[c].uv[1] });
				}
			return island;
		}

		void rotate(std::vector<Vec2>& points, double angle) {
			const double c = std::cos(angle), s = std::sin(angle);
			for (auto& p : points) p = { p[0] * c - p[1] * s, p[0] * s + p[1] * c };
		}

		std::vector<Vec2> convexHull(std::vector<Vec2> p) {
			std::sort(p.begin(), p.end());
			p.erase(std::unique(p.begin(), p.end()), p.end());
			if (p.size() < 3) return p;
			std::vector<Vec2> hull(2 * p.size());
			size_t k = 0;
			for (size_t i = 0; i < p.size(); ++i) {
				while (k >= 2 && cross2(hull[k - 2], hull[k - 1], p[i]) <= 0) --k;
				hull[k++] = p[i];
			}
			for (size_t i = p.size() - 1, lower = k + 1; i-- > 0;) {
				while (k >= lower && cross2(hull[k - 2], hull[k - 1], p[i]) <= 0) --k;
				hull[k++] = p[i];
			}
			hull.resize(k - 1);
			return hull;
		}

		// The turn in (-45, 45] degrees that gives the smallest bounding rectangle (ties: the smallest turn).
		double smallestRectAngle(const std::vector<Vec2>& points) {
			const std::vector<Vec2> hull = convexHull(points);
			if (hull.size() < 3) return 0;
			auto area = [&](double angle) {
				const double c = std::cos(angle), s = std::sin(angle);
				double lo[2] = { 1e300, 1e300 }, hi[2] = { -1e300, -1e300 };
				for (const auto& p : hull) {
					const double x = p[0] * c - p[1] * s, y = p[0] * s + p[1] * c;
					lo[0] = std::min(lo[0], x); hi[0] = std::max(hi[0], x);
					lo[1] = std::min(lo[1], y); hi[1] = std::max(hi[1], y);
				}
				return (hi[0] - lo[0]) * (hi[1] - lo[1]);
			};
			double best = 0, bestArea = area(0);
			for (size_t i = 0; i < hull.size(); ++i) {
				const Vec2& a = hull[i];
				const Vec2& b = hull[(i + 1) % hull.size()];
				double angle = std::remainder(-std::atan2(b[1] - a[1], b[0] - a[0]), kPi / 2);
				if (angle <= -kPi / 4 + 1e-12) angle += kPi / 2;
				const double value = area(angle);
				if (value < bestArea * (1 - 1e-6) || (value <= bestArea * (1 + 1e-6) && std::fabs(angle) < std::fabs(best) - 1e-9)) {
					best = angle;
					bestArea = std::min(bestArea, value);
				}
			}
			return best;
		}

		// Surface and UV area (absolute) of the island's triangles.
		std::pair<double, double> islandAreas(const EditableMesh& mesh, const std::map<uint32_t, Vec3>& pos, const Island& island) {
			double surface = 0, flat = 0;
			size_t base = 0;
			for (size_t f : island.faces) {
				const auto& loop = mesh.faces[f].loop;
				for (size_t i = 1; i + 1 < loop.size(); ++i) {
					const Vec3 p0 = pos.at(loop[0].vertex), e1 = sub(pos.at(loop[i].vertex), p0), e2 = sub(pos.at(loop[i + 1].vertex), p0);
					const double g = dot(e1, e1) * dot(e2, e2) - dot(e1, e2) * dot(e1, e2);
					surface += 0.5 * std::sqrt(std::max(g, 0.0));
					flat += 0.5 * std::fabs(cross2(island.uv[base], island.uv[base + i], island.uv[base + i + 1]));
				}
				base += loop.size();
			}
			return { surface, flat };
		}

		// Scales the islands to their surface area, optionally turns them, shelf packs them and writes the corner UVs.
		bool placeIslands(const std::map<uint32_t, Vec3>& pos, std::vector<Island>& islands, float margin, bool turn, EditableMesh& work,
		                  std::string* error) {
			std::vector<detail::PackRect> rects(islands.size());
			std::vector<Vec2> lows(islands.size());
			for (size_t i = 0; i < islands.size(); ++i) {
				Island& island = islands[i];
				const auto [surface, flat] = islandAreas(work, pos, island);
				if (!(flat > 1e-14) || !(surface > 0))
					return fail(error, "the UV island of face " + std::to_string(work.faces[island.faces.front()].id) + " has no area; unwrap it first");
				const double k = std::sqrt(surface / flat);
				for (auto& p : island.uv) p = { p[0] * k, p[1] * k };
				if (turn) rotate(island.uv, smallestRectAngle(island.uv));
				double lo[2] = { 1e300, 1e300 }, hi[2] = { -1e300, -1e300 };
				for (const auto& p : island.uv)
					for (int d = 0; d < 2; ++d) { lo[d] = std::min(lo[d], p[d]); hi[d] = std::max(hi[d], p[d]); }
				lows[i] = { lo[0], lo[1] };
				rects[i].w = hi[0] - lo[0];
				rects[i].h = hi[1] - lo[1];
			}
			const double scale = detail::shelfPack(rects, margin);
			for (size_t i = 0; i < islands.size(); ++i)
				for (size_t j = 0; j < islands[i].corners.size(); ++j) {
					const auto [f, c] = islands[i].corners[j];
					float* uv = work.faces[f].loop[c].uv;
					uv[0] = float((rects[i].x + (islands[i].uv[j][0] - lows[i][0])) * scale);
					uv[1] = float((rects[i].y + (islands[i].uv[j][1] - lows[i][1])) * scale);
				}
			return true;
		}

		struct UnionFind {
			std::vector<size_t> parent;
			explicit UnionFind(size_t n) : parent(n) { std::iota(parent.begin(), parent.end(), size_t(0)); }
			size_t find(size_t i) {
				while (parent[i] != i) i = parent[i] = parent[parent[i]];
				return i;
			}
			void unite(size_t a, size_t b) {
				a = find(a); b = find(b);
				if (a != b) parent[std::max(a, b)] = std::min(a, b);
			}
		};

		// Least-squares conformal map of one chart into island.uv. The chart is cut along its seams first: two corners of a
		// vertex stay one UV vertex only when they are joined through non-seam edges of the chart.
		bool flattenChart(const EditableMesh& mesh, const std::map<uint32_t, Vec3>& pos, Island& island, std::string* error) {
			const std::string name = "the chart of face " + std::to_string(mesh.faces[island.faces.front()].id);
			std::vector<size_t> firstCorner;
			std::map<std::pair<uint32_t, uint32_t>, std::vector<std::pair<size_t, size_t>>> edgeUses;  // edge -> (face slot, corner)
			size_t corners = 0;
			for (size_t slot = 0; slot < island.faces.size(); ++slot) {
				const auto& loop = mesh.faces[island.faces[slot]].loop;
				firstCorner.push_back(corners);
				for (size_t i = 0; i < loop.size(); ++i) {
					const uint32_t a = loop[i].vertex, b = loop[(i + 1) % loop.size()].vertex;
					edgeUses[{ std::min(a, b), std::max(a, b) }].push_back({ slot, i });
				}
				corners += loop.size();
			}
			auto cornerOf = [&](size_t slot, size_t i, uint32_t vertex) {
				const auto& loop = mesh.faces[island.faces[slot]].loop;
				return firstCorner[slot] + (loop[i].vertex == vertex ? i : (i + 1) % loop.size());
			};
			UnionFind merged(corners);
			for (const auto& [edge, uses] : edgeUses) {
				if (uses.size() != 2 || std::binary_search(mesh.seams.begin(), mesh.seams.end(), edge)) continue;
				for (uint32_t v : { edge.first, edge.second })
					merged.unite(cornerOf(uses[0].first, uses[0].second, v), cornerOf(uses[1].first, uses[1].second, v));
			}

			// UV vertices, in corner order.
			std::vector<int> node(corners, -1);
			std::map<size_t, int> roots;
			std::vector<Vec3> at;
			for (size_t slot = 0; slot < island.faces.size(); ++slot) {
				const auto& loop = mesh.faces[island.faces[slot]].loop;
				for (size_t i = 0; i < loop.size(); ++i) {
					const auto [it, added] = roots.try_emplace(merged.find(firstCorner[slot] + i), int(at.size()));
					if (added) at.push_back(pos.at(loop[i].vertex));
					node[firstCorner[slot] + i] = it->second;
				}
			}

			// A disk has V - E + F = 1 (closed surfaces and rings do not).
			std::map<std::pair<int, int>, int> uvEdges;
			for (size_t slot = 0; slot < island.faces.size(); ++slot) {
				const size_t n = mesh.faces[island.faces[slot]].loop.size();
				for (size_t i = 0; i < n; ++i) {
					const int a = node[firstCorner[slot] + i], b = node[firstCorner[slot] + (i + 1) % n];
					++uvEdges[{ std::min(a, b), std::max(a, b) }];
				}
			}
			const long long chi = (long long)at.size() - (long long)uvEdges.size() + (long long)island.faces.size();
			if (chi != 1) return fail(error, name + " cannot be laid flat (it is closed, ring-shaped or has a handle); mark more seams");

			// Pin the two boundary vertices that are farthest apart.
			std::set<int> boundary;
			for (const auto& [e, uses] : uvEdges)
				if (uses == 1) { boundary.insert(e.first); boundary.insert(e.second); }
			int pinA = -1, pinB = -1;
			double far = 0;
			for (auto i = boundary.begin(); i != boundary.end(); ++i)
				for (auto j = std::next(i); j != boundary.end(); ++j) {
					const Vec3 d = sub(at[*i], at[*j]);
					if (dot(d, d) > far) { far = dot(d, d); pinA = *i; pinB = *j; }
				}
			if (pinA < 0) return fail(error, name + " has no boundary to pin; mark more seams");

			// Unknowns: (u, v) of every other vertex.
			std::vector<int> column(at.size(), -1);
			int unknowns = 0;
			for (size_t v = 0; v < at.size(); ++v)
				if (int(v) != pinA && int(v) != pinB) { column[v] = unknowns; unknowns += 2; }
			std::vector<Vec2> flat(at.size(), Vec2{ 0, 0 });
			flat[pinB] = { std::sqrt(far), 0 };

			std::vector<Eigen::Triplet<double>> entries;
			std::vector<double> rhs;
			for (size_t slot = 0; slot < island.faces.size(); ++slot) {
				const size_t n = mesh.faces[island.faces[slot]].loop.size();
				for (size_t i = 1; i + 1 < n; ++i) {
					const int ids[3] = { node[firstCorner[slot]], node[firstCorner[slot] + i], node[firstCorner[slot] + i + 1] };
					const Vec3 e1 = sub(at[ids[1]], at[ids[0]]), e2 = sub(at[ids[2]], at[ids[0]]);
					const double x1 = std::sqrt(dot(e1, e1));
					if (!(x1 > 0)) continue;
					const double x2 = dot(e1, e2) / x1, y2 = std::sqrt(std::max(dot(e2, e2) - x2 * x2, 0.0));
					const double twiceArea = x1 * y2;
					if (!(twiceArea > 1e-20)) continue;
					// The triangle is conformal when sum(w_j * (u_j + i v_j)) = 0, w_j = the edge opposite corner j in its own plane.
					const Vec2 w[3] = { { x2 - x1, y2 }, { -x2, -y2 }, { x1, 0 } };
					const double k = 1.0 / std::sqrt(twiceArea);
					const int row = int(rhs.size());
					rhs.push_back(0); rhs.push_back(0);
					for (int j = 0; j < 3; ++j) {
						const double re = w[j][0] * k, im = w[j][1] * k;
						const int c = column[ids[j]];
						if (c >= 0) {
							entries.emplace_back(row, c, re);      entries.emplace_back(row, c + 1, -im);
							entries.emplace_back(row + 1, c, im);  entries.emplace_back(row + 1, c + 1, re);
						}
						else {
							rhs[row] -= re * flat[ids[j]][0] - im * flat[ids[j]][1];
							rhs[row + 1] -= im * flat[ids[j]][0] + re * flat[ids[j]][1];
						}
					}
				}
			}
			if (unknowns > 0) {
				if (rhs.empty()) return fail(error, name + " has no area");
				Eigen::SparseMatrix<double> a(int(rhs.size()), unknowns);
				a.setFromTriplets(entries.begin(), entries.end());
				const Eigen::SparseMatrix<double> normal = a.transpose() * a;
				const Eigen::VectorXd b = a.transpose() * Eigen::Map<const Eigen::VectorXd>(rhs.data(), Eigen::Index(rhs.size()));
				Eigen::SimplicialLDLT<Eigen::SparseMatrix<double>> solver(normal);
				if (solver.info() != Eigen::Success) return fail(error, name + " could not be solved (degenerate faces)");
				const Eigen::VectorXd x = solver.solve(b);
				if (solver.info() != Eigen::Success || !x.allFinite()) return fail(error, name + " could not be solved (degenerate faces)");
				for (size_t v = 0; v < at.size(); ++v)
					if (column[v] >= 0) flat[v] = { x[column[v]], x[column[v] + 1] };
			}
			for (size_t c = 0; c < corners; ++c) island.uv[c] = flat[node[c]];
			return true;
		}

		// Turns a flattened chart so that the surface direction world +Y (-Z where +Y is not in the surface) points up in UV.
		void turnUpright(const EditableMesh& mesh, const std::map<uint32_t, Vec3>& pos, Island& island) {
			const Vec3 references[2] = { { 0, 1, 0 }, { 0, 0, -1 } };
			for (const Vec3& up : references) {
				Vec2 sum{ 0, 0 };
				double weight = 0;
				size_t base = 0;
				for (size_t f : island.faces) {
					const auto& loop = mesh.faces[f].loop;
					for (size_t i = 1; i + 1 < loop.size(); ++i) {
						const Vec3 p0 = pos.at(loop[0].vertex), e1 = sub(pos.at(loop[i].vertex), p0), e2 = sub(pos.at(loop[i + 1].vertex), p0);
						const double g11 = dot(e1, e1), g12 = dot(e1, e2), g22 = dot(e2, e2), det = g11 * g22 - g12 * g12;
						if (!(det > 1e-20)) continue;
						const double r1 = dot(e1, up), r2 = dot(e2, up);
						const double a = (g22 * r1 - g12 * r2) / det, b = (g11 * r2 - g12 * r1) / det;
						const double area = 0.5 * std::sqrt(det);
						for (int d = 0; d < 2; ++d)
							sum[d] += area * (a * (island.uv[base + i][d] - island.uv[base][d]) + b * (island.uv[base + i + 1][d] - island.uv[base][d]));
						weight += area;
					}
					base += loop.size();
				}
				if (std::hypot(sum[0], sum[1]) > 0.1 * weight) {
					rotate(island.uv, kPi / 2 - std::atan2(sum[1], sum[0]));
					return;
				}
			}
		}

		// UV islands among the faces (mesh.faces indices), in mesh face order.
		std::vector<std::vector<size_t>> islandsOf(const EditableMesh& mesh, const std::set<uint32_t>& faceIds) {
			std::vector<size_t> faces;
			for (size_t i = 0; i < mesh.faces.size(); ++i)
				if (faceIds.count(mesh.faces[i].id)) faces.push_back(i);
			struct Use { size_t slot; const float* uvLow; const float* uvHigh; };
			std::map<std::pair<uint32_t, uint32_t>, std::vector<Use>> edges;
			for (size_t slot = 0; slot < faces.size(); ++slot) {
				const auto& loop = mesh.faces[faces[slot]].loop;
				for (size_t i = 0; i < loop.size(); ++i) {
					const EditableCorner* a = &loop[i];
					const EditableCorner* b = &loop[(i + 1) % loop.size()];
					if (a->vertex > b->vertex) std::swap(a, b);
					edges[{ a->vertex, b->vertex }].push_back({ slot, a->uv, b->uv });
				}
			}
			auto same = [](const float* a, const float* b) { return std::fabs(a[0] - b[0]) <= kUvEqual && std::fabs(a[1] - b[1]) <= kUvEqual; };
			UnionFind joined(faces.size());
			for (const auto& [edge, uses] : edges)
				for (size_t i = 1; i < uses.size(); ++i)
					if (same(uses[0].uvLow, uses[i].uvLow) && same(uses[0].uvHigh, uses[i].uvHigh)) joined.unite(uses[0].slot, uses[i].slot);
			std::map<size_t, size_t> roots;
			std::vector<std::vector<size_t>> out;
			for (size_t slot = 0; slot < faces.size(); ++slot) {
				const auto [it, added] = roots.try_emplace(joined.find(slot), out.size());
				if (added) out.emplace_back();
				out[it->second].push_back(faces[slot]);
			}
			return out;
		}
	}

	namespace {
		using Triangle2 = std::array<Vec2, 3>;

		// Whether the interiors overlap: no edge of either triangle separates them (touching does not count).
		bool overlaps(const Triangle2& a, const Triangle2& b, double slack) {
			for (const Triangle2* t : { &a, &b })
				for (int e = 0; e < 3; ++e) {
					const Vec2& p = (*t)[e];
					const Vec2& q = (*t)[(e + 1) % 3];
					const Vec2 axis{ p[1] - q[1], q[0] - p[0] };
					const double length = std::hypot(axis[0], axis[1]);
					if (!(length > 0)) continue;
					double lo[2] = { 1e300, 1e300 }, hi[2] = { -1e300, -1e300 };
					for (int k = 0; k < 3; ++k) {
						const double x = a[k][0] * axis[0] + a[k][1] * axis[1], y = b[k][0] * axis[0] + b[k][1] * axis[1];
						lo[0] = std::min(lo[0], x); hi[0] = std::max(hi[0], x);
						lo[1] = std::min(lo[1], y); hi[1] = std::max(hi[1], y);
					}
					if (std::min(hi[0], hi[1]) - std::max(lo[0], lo[1]) <= slack * length) return false;
				}
			return true;
		}

		// A chart whose faces all look towards its projection direction can still cover itself where the surface passes
		// over itself (a limb in front of the body). Such a chart is divided into connected parts that do not; every part
		// keeps the direction of the whole chart, so no face turns away.
		void splitCovered(const EditableMesh& mesh, const std::map<uint32_t, size_t>& index, const std::map<uint32_t, Vec3>& pos,
		                  std::map<uint32_t, std::vector<uint32_t>>& neighbours, detail::FaceChart&& chart, std::vector<detail::FaceChart>& out) {
			const double length = std::sqrt(dot(chart.normal, chart.normal));
			if (!(length > 1e-12) || chart.faces.size() < 2) { out.push_back(std::move(chart)); return; }
			const Vec3 n{ chart.normal[0] / length, chart.normal[1] / length, chart.normal[2] / length };
			const Vec3 helper = std::fabs(n[0]) < 0.9 ? Vec3{ 1, 0, 0 } : Vec3{ 0, 1, 0 };
			Vec3 u{ helper[1] * n[2] - helper[2] * n[1], helper[2] * n[0] - helper[0] * n[2], helper[0] * n[1] - helper[1] * n[0] };
			const double ul = std::sqrt(dot(u, u));
			u = { u[0] / ul, u[1] / ul, u[2] / ul };
			const Vec3 v{ n[1] * u[2] - n[2] * u[1], n[2] * u[0] - n[0] * u[2], n[0] * u[1] - n[1] * u[0] };

			std::map<uint32_t, std::vector<Triangle2>> triangles;
			double area = 0;
			size_t count = 0;
			for (uint32_t id : chart.faces) {
				const auto& loop = mesh.faces[index.at(id)].loop;
				std::vector<Vec2> flat;
				for (const auto& corner : loop) flat.push_back({ dot(pos.at(corner.vertex), u), dot(pos.at(corner.vertex), v) });
				for (size_t i = 1; i + 1 < flat.size(); ++i) {
					triangles[id].push_back({ flat[0], flat[i], flat[i + 1] });
					area += 0.5 * std::fabs(cross2(flat[0], flat[i], flat[i + 1]));
					++count;
				}
			}
			const double cell = std::max(2.0 * std::sqrt(area / double(count)), 1e-9), slack = cell * 1e-5;
			std::set<uint32_t> waiting(chart.faces.begin(), chart.faces.end());
			while (!waiting.empty()) {
				detail::FaceChart part;
				part.normal = chart.normal;
				std::map<std::pair<long long, long long>, std::vector<const Triangle2*>> grid;
				const auto visit = [&](const Triangle2& t, const auto& call) {
					const long long x0 = (long long)std::floor(std::min({ t[0][0], t[1][0], t[2][0] }) / cell);
					const long long x1 = (long long)std::floor(std::max({ t[0][0], t[1][0], t[2][0] }) / cell);
					const long long y0 = (long long)std::floor(std::min({ t[0][1], t[1][1], t[2][1] }) / cell);
					const long long y1 = (long long)std::floor(std::max({ t[0][1], t[1][1], t[2][1] }) / cell);
					for (long long x = x0; x <= x1; ++x)
						for (long long y = y0; y <= y1; ++y) call(std::make_pair(x, y));
				};
				const auto place = [&](uint32_t id) {
					for (const Triangle2& t : triangles[id]) {
						bool covered = false;
						visit(t, [&](const auto& key) {
							const auto found = grid.find(key);
							if (found == grid.end() || covered) return;
							for (const Triangle2* other : found->second) covered = covered || overlaps(t, *other, slack);
						});
						if (covered) return false;
					}
					for (const Triangle2& t : triangles[id]) visit(t, [&](const auto& key) { grid[key].push_back(&t); });
					waiting.erase(id);
					part.faces.push_back(id);
					return true;
				};
				const uint32_t first = *waiting.begin();
				if (!place(first)) { waiting.erase(first); part.faces.push_back(first); } // a face that covers itself
				for (size_t next = 0; next < part.faces.size(); ++next)
					for (uint32_t nb : neighbours[part.faces[next]])
						if (waiting.count(nb)) place(nb);
				out.push_back(std::move(part));
			}
		}
	}

	namespace detail {

		bool splitCharts(const EditableMesh& in, const std::vector<uint32_t>& faceIds, float angleDeg, std::vector<FaceChart>& charts,
		                 std::string* error, bool planar) {
			if (faceIds.empty()) return fail(error, "no faces selected");
			if (!std::isfinite(angleDeg) || angleDeg <= 0.f || angleDeg > 180.f) return fail(error, "the chart angle must be between 0 and 180 degrees");
			const std::set<uint32_t> selected(faceIds.begin(), faceIds.end());
			const std::map<uint32_t, size_t> index = faceIndexOf(in);
			if (!checkFaces(index, faceIds, error)) return false;

			struct Info { std::array<double, 3> n{ 0, 0, 0 }; double area = 0; };  // unit normal and area
			std::map<uint32_t, Info> info;
			std::map<std::pair<uint32_t, uint32_t>, std::vector<uint32_t>> edgeFaces;
			for (const auto& f : in.faces) {
				if (!selected.count(f.id)) continue;
				float n[3];
				const float twice = newellNormal(in, f, n);
				if (!(twice > 1e-12f)) return fail(error, "face " + std::to_string(f.id) + " has no area");
				info[f.id] = { { n[0] / twice, n[1] / twice, n[2] / twice }, 0.5 * twice };
				for (size_t i = 0; i < f.loop.size(); ++i) {
					uint32_t a = f.loop[i].vertex, b = f.loop[(i + 1) % f.loop.size()].vertex;
					if (a > b) std::swap(a, b);
					edgeFaces[{ a, b }].push_back(f.id);
				}
			}
			std::map<uint32_t, std::vector<uint32_t>> neighbours;
			for (const auto& e : edgeFaces) {
				if (std::binary_search(in.seams.begin(), in.seams.end(), e.first)) continue;   // a marked seam separates charts
				for (uint32_t x : e.second) for (uint32_t y : e.second) if (x != y) neighbours[x].push_back(y);
			}

			// Flood fill, comparing each candidate with the chart's running average normal. `seedLimit` also bounds the angle to the
			// first face of the chart (-2 = no bound).
			const bool unlimited = angleDeg >= 180.f;
			const double limit = std::cos(double(angleDeg) * kPi / 180.0) - 1e-9;
			const auto length = [](const std::array<double, 3>& v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); };
			const auto dot = [](const std::array<double, 3>& a, const std::array<double, 3>& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
			std::set<uint32_t> done;
			const auto flood = [&](uint32_t first, double seedLimit) {
				FaceChart chart;
				const std::array<double, 3> seed = info[first].n;
				std::vector<uint32_t> stack{ first };
				done.insert(first);
				while (!stack.empty()) {
					const uint32_t cur = stack.back(); stack.pop_back();
					chart.faces.push_back(cur);
					const Info& ci = info[cur];
					for (int k = 0; k < 3; ++k) chart.normal[k] += ci.n[k] * ci.area;
					for (uint32_t nb : neighbours[cur]) {
						if (done.count(nb)) continue;
						const double len = length(chart.normal);
						const Info& ni = info[nb];
						const double d = len > 1e-12 ? dot(chart.normal, ni.n) / len : 1.0;
						if (!unlimited && (d < limit || dot(seed, ni.n) < seedLimit)) continue;
						done.insert(nb);
						stack.push_back(nb);
					}
				}
				return chart;
			};
			// The running average drifts across a curved surface, so a chart can end up with faces turned away from the direction
			// it is projected along; those fold over their neighbours. Such a chart is split again, bounded by its seed face too:
			// with both bounds at most 44 degrees every face stays within 88 degrees of the average.
			const double strict = std::cos(std::min(double(angleDeg), 44.0) * kPi / 180.0) - 1e-9;
			charts.clear();
			for (const auto& f : in.faces) {
				if (!selected.count(f.id) || done.count(f.id)) continue;
				FaceChart chart = flood(f.id, -2.0);
				const double len = length(chart.normal);
				const bool folds = planar && !unlimited && std::any_of(chart.faces.begin(), chart.faces.end(), [&](uint32_t id) {
					return !(dot(chart.normal, info[id].n) > 0.02 * len);
				});
				if (!folds) { charts.push_back(std::move(chart)); continue; }
				for (uint32_t id : chart.faces) done.erase(id);
				const std::set<uint32_t> members(chart.faces.begin(), chart.faces.end());
				// Faces outside this chart are either done already or wait for their own turn.
				std::vector<uint32_t> held;
				for (const auto& other : in.faces)
					if (selected.count(other.id) && !members.count(other.id) && done.insert(other.id).second) held.push_back(other.id);
				for (const auto& member : in.faces)
					if (members.count(member.id) && !done.count(member.id)) charts.push_back(flood(member.id, strict));
				for (uint32_t id : held) done.erase(id);
			}
			if (planar && !unlimited) {
				const std::map<uint32_t, Vec3> pos = positionsOf(in);
				std::vector<FaceChart> parts;
				for (auto& chart : charts) splitCovered(in, index, pos, neighbours, std::move(chart), parts);
				charts = std::move(parts);
			}
			return true;
		}

		double shelfPack(std::vector<PackRect>& rects, float margin) {
			// In model units; the gap is a fraction of the packed size so it survives the final scale.
			double totalArea = 0, maxW = 0;
			for (const auto& r : rects) { totalArea += std::max(r.w, 1e-6) * std::max(r.h, 1e-6); maxW = std::max(maxW, r.w); }
			const double gap = double(margin) * std::sqrt(totalArea);
			std::vector<size_t> order(rects.size());
			for (size_t i = 0; i < order.size(); ++i) order[i] = i;
			std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return rects[a].h > rects[b].h; });
			const double shelfWidth = std::max(maxW + gap, std::sqrt(totalArea) * 1.15 + gap);
			double cx = gap * 0.5, cy = gap * 0.5, rowH = 0, usedW = 0;
			for (size_t i : order) {
				PackRect& r = rects[i];
				if (cx > gap * 0.5 && cx + r.w + gap > shelfWidth) { cx = gap * 0.5; cy += rowH + gap; rowH = 0; }
				r.x = cx; r.y = cy;
				cx += r.w + gap;
				rowH = std::max(rowH, r.h);
				usedW = std::max(usedW, cx);
			}
			const double usedH = cy + rowH + gap * 0.5;
			return 1.0 / std::max({ usedW, usedH, 1e-9 });
		}

	}

	bool unwrapFacesConformal(const EditableMesh& in, const std::vector<uint32_t>& faceIds, float angleDeg, float margin,
	                          EditableMesh& out, std::string* error, size_t* charts) {
		std::vector<detail::FaceChart> split;
		if (!checkMargin(margin, error) || !detail::splitCharts(in, faceIds, angleDeg, split, error)) return false;
		const std::map<uint32_t, Vec3> pos = positionsOf(in);
		const std::map<uint32_t, size_t> index = faceIndexOf(in);
		std::vector<Island> islands;
		for (const auto& chart : split) {
			std::vector<size_t> faces;
			for (uint32_t id : chart.faces) faces.push_back(index.at(id));
			std::sort(faces.begin(), faces.end());
			Island island = makeIsland(in, faces);
			if (!flattenChart(in, pos, island, error)) return false;
			turnUpright(in, pos, island);
			islands.push_back(std::move(island));
		}
		EditableMesh work = in;
		if (!placeIslands(pos, islands, margin, true, work, error) || !work.validate(error)) return false;
		work.revision = nextEditableRevision();
		out = std::move(work);
		if (charts) *charts = islands.size();
		return true;
	}

	bool packUvIslands(const EditableMesh& in, float margin, bool turn, EditableMesh& out, std::string* error, size_t* islands) {
		if (!checkMargin(margin, error)) return false;
		if (in.faces.empty()) return fail(error, "the mesh has no faces");
		std::set<uint32_t> all;
		for (const auto& f : in.faces) all.insert(f.id);
		std::vector<Island> list;
		for (const auto& faces : islandsOf(in, all)) list.push_back(makeIsland(in, faces));
		EditableMesh work = in;
		if (!placeIslands(positionsOf(in), list, margin, turn, work, error) || !work.validate(error)) return false;
		work.revision = nextEditableRevision();
		out = std::move(work);
		if (islands) *islands = list.size();
		return true;
	}

	bool uvIslandFaces(const EditableMesh& in, const std::vector<uint32_t>& faceIds, std::vector<uint32_t>& out, std::string* error) {
		if (!checkFaces(faceIndexOf(in), faceIds, error)) return false;
		const std::set<uint32_t> seeds(faceIds.begin(), faceIds.end());
		std::set<uint32_t> all;
		for (const auto& f : in.faces) all.insert(f.id);
		std::vector<uint32_t> found;
		for (const auto& island : islandsOf(in, all)) {
			if (std::none_of(island.begin(), island.end(), [&](size_t f) { return seeds.count(in.faces[f].id) != 0; })) continue;
			for (size_t f : island) found.push_back(in.faces[f].id);
		}
		std::sort(found.begin(), found.end());
		out = std::move(found);
		return true;
	}

	bool measureUv(const EditableMesh& in, const std::vector<uint32_t>& faceIds, UvMetrics& out, std::string* error,
	               std::vector<std::array<float, 2>>* perFace) {
		if (!checkFaces(faceIndexOf(in), faceIds, error)) return false;
		const std::set<uint32_t> selected(faceIds.begin(), faceIds.end());
		const std::map<uint32_t, Vec3> pos = positionsOf(in);
		UvMetrics m;
		m.charts = islandsOf(in, selected).size();
		double totalSurface = 0, totalFlat = 0, errorSum = 0;
		std::vector<double> ratios;
		struct Face { double angle = 0, surface = 0, flat = 0; size_t corners = 0; };
		std::vector<Face> faces;
		for (const auto& f : in.faces) {
			if (!selected.count(f.id)) continue;
			Face sums;
			for (size_t i = 1; i + 1 < f.loop.size(); ++i) {
				const size_t corner[3] = { 0, i, i + 1 };
				Vec3 p[3];
				Vec2 q[3];
				for (int k = 0; k < 3; ++k) {
					p[k] = pos.at(f.loop[corner[k]].vertex);
					q[k] = { f.loop[corner[k]].uv[0], f.loop[corner[k]].uv[1] };
				}
				const Vec3 e1 = sub(p[1], p[0]), e2 = sub(p[2], p[0]);
				const double surface = 0.5 * std::sqrt(std::max(dot(e1, e1) * dot(e2, e2) - dot(e1, e2) * dot(e1, e2), 0.0));
				if (!(surface > 1e-20)) continue;
				const double flat = 0.5 * cross2(q[0], q[1], q[2]);
				++m.triangles;
				if (flat < 0) ++m.flipped;
				totalSurface += surface;
				totalFlat += std::fabs(flat);
				ratios.push_back(std::fabs(flat) / surface);
				sums.surface += surface;
				sums.flat += std::fabs(flat);
				for (int k = 0; k < 3; ++k) {
					const Vec3 a = sub(p[(k + 1) % 3], p[k]), b = sub(p[(k + 2) % 3], p[k]);
					const double la = std::sqrt(dot(a, a) * dot(b, b));
					const double ux = q[(k + 1) % 3][0] - q[k][0], uy = q[(k + 1) % 3][1] - q[k][1];
					const double vx = q[(k + 2) % 3][0] - q[k][0], vy = q[(k + 2) % 3][1] - q[k][1];
					const double lu = std::hypot(ux, uy) * std::hypot(vx, vy);
					const double surfaceAngle = std::acos(std::clamp(dot(a, b) / la, -1.0, 1.0));
					// A collapsed UV corner has no angle: it counts as fully wrong.
					const double uvAngle = lu > 0 ? std::acos(std::clamp((ux * vx + uy * vy) / lu, -1.0, 1.0)) : 0.0;
					const double wrong = std::fabs(uvAngle - surfaceAngle) * 180.0 / kPi;
					errorSum += wrong;
					sums.angle += wrong;
					++sums.corners;
					m.angleErrorMax = std::max(m.angleErrorMax, wrong);
				}
			}
			faces.push_back(sums);
		}
		if (perFace) {
			perFace->clear();
			for (const Face& f : faces)
				perFace->push_back({ float(f.corners ? f.angle / double(f.corners) : 0.0),
				                     float(f.surface > 0 && totalFlat > 0 ? f.flat / f.surface * totalSurface / totalFlat : 0.0) });
		}
		if (m.triangles > 0) m.angleErrorMean = errorSum / double(m.triangles * 3);
		if (totalFlat > 0 && totalSurface > 0 && !ratios.empty()) {
			const auto [lo, hi] = std::minmax_element(ratios.begin(), ratios.end());
			m.areaStretchMin = *lo * totalSurface / totalFlat;
			m.areaStretchMax = *hi * totalSurface / totalFlat;
		}
		out = m;
		return true;
	}

}
