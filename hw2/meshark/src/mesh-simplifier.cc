//
// Created by creeper on 7/20/24.
//
#include <meshark/mesh-simplifier.h>
#include <format>

namespace meshark {

Vertex MeshSimplifier::collapseEdge(Edge e) {
    auto v1 = e->firstVertex();
    auto v2 = e->secondVertex();

    // redirect v2 halfedges to v1
    for (auto h: v2->outgoingHalfEdges())
    {
        h->tail = v1;
        h->twin->tip = v1;
    }
    
    auto he1 = e->halfEdge();
    auto he2 = he1->twin;

    // t 1 & 2 means triangle 1 & 2
    auto t1_keep_e_he = he1->next->twin;
    auto t1_drop_e_he = he1->next->next->twin;
    auto t2_keep_e_he = he2->next->next->twin;
    auto t2_drop_e_he = he2->next->twin;

    if (v1->halfEdge() == he2 || v1->halfEdge() == he1->next)
        v1->halfEdge() = t2_keep_e_he;
    if (he1->next->tip->halfEdge() == he1->next->next)
        he1->next->tip->halfEdge() = t1_keep_e_he;
    if (he2->next->tip->halfEdge() == he2->next->next)
        he2->next->tip->halfEdge() = t2_drop_e_he;

    auto stitch = [&](HalfEdge keep, HalfEdge drop)
    {
        if (drop->face->edge() == drop->edge)
            drop->face->edge() = keep->edge;
        keep->twin = drop;
        drop->twin = keep;
        keep->edge->halfEdge() = keep;
        eraseEdgeMapping(drop->edge);
        edge_collapse_cost.removeEdgeData(drop->edge);
        mesh.removeEdge(drop->edge);
        drop->edge = keep->edge;
    };

    stitch(t1_keep_e_he, t1_drop_e_he);
    stitch(t2_keep_e_he, t2_drop_e_he);

    eraseEdgeMapping(e);
    edge_collapse_cost.removeEdgeData(e);
    mesh.removeEdge(e);

    auto remove_face_hes = [&](HalfEdge h) {
        mesh.removeFace(h->face);
        mesh.removeHalfEdge(h->next->next);
        mesh.removeHalfEdge(h->next);
        mesh.removeHalfEdge(h);
    };
    remove_face_hes(he1);
    remove_face_hes(he2);

    Q.removeVertexData(v2);
    mesh.removeVertex(v2);

    return v1;
}

static bool wouldFlipFaces(const GeometryMesh &mesh, Edge e, const glm::vec3 &pos) {
    auto he1 = e->halfEdge();
    auto he2 = he1->twin;
    auto v1 = he1->tip;
    auto v2 = he1->tail;
    Face removed1 = he1->face;
    Face removed2 = he2->face;

    for (Vertex v : {v1, v2}) {
        const glm::vec3 p0 = mesh.pos(v);
        for (auto h : v->outgoingHalfEdges()) {
            Face f = h->face;
            if (!f || f == removed1 || f == removed2)
                continue;

            const glm::vec3 p1 = mesh.pos(h->tip);
            const glm::vec3 p2 = mesh.pos(h->next->tip);
            const glm::vec3 e_opp = p2 - p1;

            const glm::vec3 oldN = glm::cross(p1 - p0, e_opp);
            const glm::vec3 newN = glm::cross(p1 - pos, e_opp);

            const float d = glm::dot(oldN, newN);
            if (d <= 0.0f || glm::dot(newN, newN) < 1e-12f)
                return true;
        }
    }
    return false;
}

MeshSimplifier::MinCostEdgeCollapsingResult MeshSimplifier::collapseMinCostEdge() {
    auto min_cost_edge = cost_edge_map.begin()->second;
    bool isCollapsable = mesh.isCollapsable(min_cost_edge);
    if (isCollapsable)
    {
        auto pos = computeOptimalCollapsePosition(min_cost_edge);
        if (wouldFlipFaces(mesh, min_cost_edge, pos)) {
            isCollapsable = false;
        } else {
            Vertex v = collapseEdge(min_cost_edge);
            updateVertexPos(v, pos);
        }
    }
    return {min_cost_edge, isCollapsable};
}

Real MeshSimplifier::computeEdgeCost(Edge e) const {
    auto v1 = e->firstVertex();
    auto v2 = e->secondVertex();
    glm::mat4 Q_ = Q(v1) + Q(v2);
    glm::vec3 v_ = computeOptimalCollapsePosition(e);
    glm::vec4 v(v_, 1.0f);

    return static_cast<Real>(std::max(0.0f, glm::dot(v, Q_ * v)));
}

void MeshSimplifier::runSimplify(Real alpha) {
    for (auto v : mesh.vertices())
        Q(v) = computeQuadricMatrix(v);
    for (auto e : mesh.edges()) {
        edge_collapse_cost(e) = computeEdgeCost(e);
        cost_edge_map.insert({edge_collapse_cost(e), e});
    }
    int round = 0;
    while (mesh.numEdges() > alpha * num_original_edges) {
        if (cost_edge_map.empty() || std::isinf(cost_edge_map.begin()->first))
            break;
        auto result = collapseMinCostEdge();
        round++;
        std::cout << std::format("Round {}: ", round);
        if (!result.is_collapsable) {
            auto e = result.failed_edge;
            updateEdgeCost(e, std::numeric_limits<Real>::infinity());
            std::cout << "Min-cost edge is not collapsable, skip\n";
            continue;
        }
        std::cout << std::format("{} edges left\n", mesh.numEdges());
    }
}

glm::vec3 MeshSimplifier::computeOptimalCollapsePosition(Edge e) const {
    auto v1 = e->firstVertex();
    auto v2 = e->secondVertex();
    glm::mat4 Q_ = Q(v1) + Q(v2);

    glm::mat3 A(Q_);
    glm::vec3 b(Q_[3]);
    
    float det = glm::determinant(A);
    const float eps = 1e-6;

    // Ax = -b --> x = - A^{-1} * b
    if (std::abs(det) > eps) {
        return -glm::inverse(A) * b;
    }

    std::array<glm::vec3, 3> candidates = {
        mesh.pos(v1),
        mesh.pos(v2),
        0.5f * (mesh.pos(v1) + mesh.pos(v2))
    };

    auto computeQuadricError = [](const glm::mat4& Q, const glm::vec3& p)
    {
        glm::vec4 v(p, 1.0f);
        return glm::dot(v, Q * v);
    };

    glm::vec3 bestPos = candidates[0];
    float minErr = computeQuadricError(Q_, bestPos);

    for (size_t i = 1; i < candidates.size(); ++i) {
        float err = computeQuadricError(Q_, candidates[i]);
        if (err < minErr) {
            minErr = err;
            bestPos = candidates[i];
        }
    }

    return bestPos;
}

void MeshSimplifier::updateVertexPos(Vertex v, const glm::vec3 &pos) {
    mesh.setVertexPos(v, pos);

    std::vector<Vertex> affected_vertices;
    affected_vertices.push_back(v);
    for (auto he : v->outgoingHalfEdges()) {
        affected_vertices.push_back(he->tip);
    }

    for (auto u : affected_vertices) {
        Q(u) = computeQuadricMatrix(u);
    }

    std::vector<Edge> affected_edges;
    for (auto u : affected_vertices) {
        for (auto he : u->outgoingHalfEdges()) {
            affected_edges.push_back(he->edge);
        }
    }
    std::sort(affected_edges.begin(), affected_edges.end(), MeshElementSet<Edge>::meshElementCompare);
    affected_edges.erase(std::unique(affected_edges.begin(), affected_edges.end()), affected_edges.end());

    for (auto e : affected_edges) {
        updateEdgeCost(e, computeEdgeCost(e));
    }
}

glm::mat4 MeshSimplifier::computeQuadricMatrix(Vertex v) const {
    glm::vec3 v_pos = mesh.pos(v);
    glm::mat4 Q_v(0.0f);
    for (auto h: v->outgoingHalfEdges()) {
        auto face = h->face;
        if (!face) continue;
        glm::vec3 n = mesh.normal(face);

        float len = glm::length(n);
        if (len < 1e-6f) 
        {
            Q_v += glm::mat4(0.0f);
            continue;
        }
        n /= len;

        float d = -glm::dot(n, v_pos);
        glm::vec4 p(n, d);
        // K_p = p^T * p
        Q_v += glm::outerProduct(p, p);
    }

    return Q_v;
}

void MeshSimplifier::eraseEdgeMapping(Edge e) {
    Real cost = edge_collapse_cost(e);
    auto range = cost_edge_map.equal_range(cost);
    assert(range.first != cost_edge_map.end());
    for (auto it = range.first; it != range.second; ++it) {
        if (it->second == e) {
            cost_edge_map.erase(it);
            break;
        }
    }
}
}