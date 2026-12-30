/*
    SPDX-FileCopyrightText: 2001 Jason Harris <jharris@30doradus.org>
    SPDX-FileCopyrightText: 2021 Valentin Boettcher <hiro at protagon.space; @hiro98:tchncs.de>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "skycomponent.h"
#include "catalogsdb.h"
#include "catalogobject.h"
#include "skymesh.h"
#include "trixelcache.h"
#include "Options.h"

#include "polyfills/qstring_hash.h"
#include <QHash>
#include <unordered_map>

class SkyMesh;
class SkyMap;

/**
 * \brief Represents objects loaded from an sqlite backed, trixel
 * indexed catalog.
 *
 * The component doesn't follow the traditional list approach and
 * loads it's skyobjects into an LRU cache (`TrixelCache`). For
 * purposes of compatibility with object search etc. some of the
 * brightest objects are loaded into `m_static_objects` and registered
 * within the component system. Furthermore, if some part of the code
 * demands a pointer to a CatalogObject, it will be allocated into
 * `m_static_objects` on demand.
 *
 * If you want to access DSOs in _new_ code you should use a local
 * instance of `CatalogsDB::DBManager` instead and call `dropCache` if
 * necessary.
 *
 * \sa CatalogsDB::DBManager
 */
class CatalogsComponent : public SkyComponent
{
    public:
        using ObjectList = std::vector<CatalogObject>;

        /**
         * Constructs the Catalogscomponent with a \p parent and a
         * database file under the path \p db_filename. If \p load_ngc is
         * specified, an attempt is made to load the default catalog from
         * the default location into the db.
         *
         * The lru cache for the objects will be initialized to a capacity
         * configurable by Options::dSOCachePercentage.
         */
        explicit CatalogsComponent(SkyComposite *parent, const QString &db_filename,
                                   bool load_default = false);

        ~CatalogsComponent() override = default;

        /**
         * Draws the objects in the currently visible trixels by
         * dynamically loading them from the database.
         */
        void draw(SkyPainter *skyp) override;

        /**
         * Set the cache size to the new \p percentage.
         *
         * The cache stores the objects of a certain \p percentage of all
         * trixels. Setting `percentage = 100` short circuits the cache and loads
         * all the objects into memory. This is reasonable for catalog sizes up
         * to `10_000` objects.
         */
        void resizeCache(const int percentage)
        {
            m_mainCache.set_size(calculateCacheSize(percentage));
            m_unknownMagCache.set_size(calculateCacheSize(percentage));
        };

        /**
         * \short Search the underlying database for an object with the \p
         * name. \sa `CatalogsDB::DBManager::find_object_by_name` for
         * details.
         *
         * If multiple objects match, the one with the highest magnitude is
         * returned.
         *
         * \return a pointer to the SkyObject whose name matches the argument, or
         * a nullptr pointer if no match was found. (Due to way KStars works)
         */
        SkyObject *findByName(const QString &name, bool exact = true) override;

        void objectsInArea(QList<SkyObject *> &list, const SkyRegion &region) override;

        /**
         * Same as objectsInArea(), but optionally bypasses the selected()
         * (i.e. "Show Deep Sky Objects") check. Used by callers, such as the
         * FITS Viewer's object annotation, that need catalog objects
         * regardless of what is toggled on for the interactive Sky Map display.
         */
        void objectsInArea(QList<SkyObject *> &list, const SkyRegion &region, bool ignoreVisibility);

        SkyObject *objectNearest(SkyPoint *p, double &maxrad) override;

        /**
         * Insert an object \p obj into `m_static_objects` and return a
         * reference to the newly inserted object. If the object is
         * already present in the list, return a reference to
         * that. Furthermore the object will be updated
         * (`CatalogObject::JITupdate`) and inserted into the parent's
         * `objectLists`.
         */
        CatalogObject &insertStaticObject(const CatalogObject &obj);

        /**
         * Clear the internal cache and effectively reload all objects
         * from the database.
         */
        void dropCache()
        {
            m_mainCache.clear();
            m_unknownMagCache.clear();
            m_catalog_colors = m_db_manager.get_catalog_colors();
            m_nebula_separations_loaded = false;
        };

        /**
         * Whether to show the DSOs.
         */
        bool selected() override
        {
            return Options::showDeepSky();
        };

        /**
         * @return whether an unknown-magnitude catalog object passes surface-brightness and size filters.
         */
        static bool shouldDrawUnknownMagObject(const CatalogObject &object, double sizeScale,
                                               double maglim, double zoomFactor);

        /** Maps the id of a nebula to its separation in radians, see `nebulaSeparations`. */
        using SeparationMap = QHash<CatalogObject::oid, double>;

        /**
         * @return whether \p object is subject to the nebula density limit: dark and gaseous
         * nebulae of the add-on catalogs (e.g. Lynds, Sharpless). The objects of the user
         * catalog and of the default catalog (OpenNGC) are never thinned out.
         */
        static bool isThinnedNebula(const CatalogObject &object);

        /**
         * Compute the angular distance of each thinned nebula to the nearest larger nebula of
         * the same catalog. The largest nebula of a catalog gets an infinite separation.
         *
         * Drawing only the nebulae whose separation covers a given number of pixels keeps any
         * two of them at least that far apart. As this depends on the zoom level only, nebulae
         * neither appear nor vanish while panning, and zooming in only ever adds some.
         */
        static SeparationMap nebulaSeparations(const CatalogsDB::CatalogObjectList &objects);

        /**
         * @return the minimum distance in pixels between two nebulae of the same catalog for a
         * \p density in percent. It is zero, i.e. there is no limit, for a density of 100.
         */
        static double nebulaSpacing(int density);

        /**
         * @return whether a nebula with the given \p separation (in radians) is at least \p spacing
         * pixels away from the larger ones. Always true when zoomed in deeply, so that nebulae at
         * the same position as a larger one can be seen, too.
         */
        static bool isNebulaSeparated(double separation, double zoomFactor, double spacing);

    private:
        /**
         * The database interface for the catalog.
         */
        CatalogsDB::DBManager m_db_manager;

        /**
         * A pointer to a SkyMesh of the appropriate level.
         *
         * @note The use of a pointer here is a legacy from the
         * SkyComponent implementation.
         */
        SkyMesh *m_skyMesh;

        /**
         * The main container for the currently loaded objects.
         */
        ObjectList m_objects;

        /**
         * The cache holding the DSOs of known magnitude
         */
        TrixelCache<ObjectList> m_mainCache;

        /**
         * The cache holding the DSOs of unknown magnitude
         */
        TrixelCache<ObjectList> m_unknownMagCache;

        /**
         * A trixel indexed map of lists containing manually loaded
         * `CatalogObject`s.
         *
         * Because some `KStars` internal code requires pointers to SkyObjects
         * and this component doesn't hold its objects, we have create a space to
         * to own the objects that we create in methods like `findByName`. Thus it
         * is expected that this list won't hold many objects and doesn't have to
         * be emptied at runtime. The objects in this map are not drawn and have
         * to be updated manually.
         *
         * __No objects should ever be removed from this list, as references and
         * pointers to list members are required to remain valid.__
         *
         * __In new code, a local instance of `CatalogsDB::DBManager` should be
         * used when access to CatalogObjects is required. Call `dropCache` if
         * required.__
         */
        std::unordered_map<Trixel, CatalogsDB::CatalogObjectList> m_static_objects;

        /**
         * A cache for catalog colors.
         */
        CatalogsDB::ColorMap m_catalog_colors;

        /**
         * The separations of the thinned nebulae, loaded when they are first needed.
         */
        SeparationMap m_nebula_separations;
        bool m_nebula_separations_loaded{ false };

        //@{
        /** Helpers */

        void updateSkyMesh(SkyMap &map, MeshBufNum_t buf = DRAW_BUF);

        /** Fill `m_nebula_separations` from the database, if necessary. */
        void loadNebulaSeparations();

        size_t calculateCacheSize(const unsigned int percentage)
        {
            return m_skyMesh->size() * percentage / 100.f;
        }

        /**
         * Try importing the old skycomponents database.
         */
        void tryImportSkyComponents();

        //@}
};
