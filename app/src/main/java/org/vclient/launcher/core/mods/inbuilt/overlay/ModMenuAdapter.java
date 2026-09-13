package org.vclient.launcher.core.mods.inbuilt.overlay;

import android.content.res.ColorStateList;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.LayoutInflater;
import android.view.View;
import android.view.ViewGroup;
import android.widget.ImageButton;
import android.widget.ImageView;
import android.widget.TextView;

import androidx.annotation.NonNull;
import androidx.recyclerview.widget.DiffUtil;
import androidx.recyclerview.widget.RecyclerView;

import com.google.android.material.switchmaterial.SwitchMaterial;

import org.vclient.launcher.R;
import org.vclient.launcher.core.mods.inbuilt.UnifiedMod;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Set;

public class ModMenuAdapter extends RecyclerView.Adapter<RecyclerView.ViewHolder> {

    private static final int VIEW_TYPE_GROUP = 0;
    // The module list is always rendered as a single vertical column of rows
    // (the layout the "Compact Mod Menu" option used to switch to), so there
    // is only one row view type now instead of a card/grid variant.
    private static final int VIEW_TYPE_MOD = 1;

    // Minecraft Java Edition selected-widget palette
    private static final int GREEN_ACCENT = 0xFF55FF55;
    private static final int GREEN_DARK = 0xFF2E7D32;
    private static final int GREEN_LIGHT_BG = 0xFF243F24;
    private static final int TEXT_WHITE = 0xFFFFFFFF;
    private static final int TEXT_DIM = 0xFF808080;
    private static final int TEXT_GREY = 0xFFCFCFCF;

    private final List<MenuItem> items = new ArrayList<>();
    private final Map<String, Boolean> toggleStates = new HashMap<>();
    private final Map<String, Boolean> favoriteStates = new HashMap<>();
    private OnModActionListener listener;

    public ModMenuAdapter() {
        setHasStableIds(true);
    }

    public interface OnModActionListener {
        void onToggle(UnifiedMod mod, boolean enabled);
        void onConfig(UnifiedMod mod);
        void onFavoriteChanged(UnifiedMod mod, boolean favorite);
    }

    public void setOnModActionListener(OnModActionListener listener) {
        this.listener = listener;
    }

    /**
     * Drops the cached rows so the next {@link #updateMods(List, Set)} call
     * rebuilds the list from scratch (used when the menu is resized).
     */
    public void resetRows() {
        items.clear();
        toggleStates.clear();
        favoriteStates.clear();
        notifyDataSetChanged();
    }

    public void updateMods(List<UnifiedMod> mods, Set<String> favoriteKeys) {
        List<MenuItem> nextItems = new ArrayList<>();
        Map<String, Boolean> nextToggleStates = new HashMap<>();
        Map<String, Boolean> nextFavoriteStates = new HashMap<>();
        String lastGroupId = null;
        for (UnifiedMod mod : mods) {
            boolean firstInGroup = !Objects.equals(mod.getGroupId(), lastGroupId);
            // One header per group, always: the list is a single column in
            // both menu sizes, so headers are what separates the groups now.
            if (firstInGroup) {
                nextItems.add(MenuItem.group(mod.getGroupId(), mod.getGroupName()));
            }
            nextItems.add(MenuItem.mod(mod));
            lastGroupId = mod.getGroupId();
            nextToggleStates.put(mod.getStableKey(), mod.isEnabled());
            nextFavoriteStates.put(mod.getStableKey(),
                favoriteKeys != null && favoriteKeys.contains(mod.getStableKey()));
        }

        List<MenuItem> oldItems = new ArrayList<>(items);
        Map<String, Boolean> oldToggleStates = new HashMap<>(toggleStates);
        Map<String, Boolean> oldFavoriteStates = new HashMap<>(favoriteStates);
        DiffUtil.DiffResult diff = DiffUtil.calculateDiff(new DiffUtil.Callback() {
            @Override
            public int getOldListSize() {
                return oldItems.size();
            }

            @Override
            public int getNewListSize() {
                return nextItems.size();
            }

            @Override
            public boolean areItemsTheSame(int oldItemPosition, int newItemPosition) {
                return oldItems.get(oldItemPosition).stableKey()
                    .equals(nextItems.get(newItemPosition).stableKey());
            }

            @Override
            public boolean areContentsTheSame(int oldItemPosition, int newItemPosition) {
                MenuItem oldItem = oldItems.get(oldItemPosition);
                MenuItem newItem = nextItems.get(newItemPosition);
                if (oldItem.isGroup() || newItem.isGroup()) {
                    return oldItem.isGroup() == newItem.isGroup()
                        && Objects.equals(oldItem.groupName, newItem.groupName);
                }
                String oldKey = oldItem.mod.getStableKey();
                String newKey = newItem.mod.getStableKey();
                return Objects.equals(oldItem.mod.getName(), newItem.mod.getName())
                    && Objects.equals(oldItem.mod.getDescription(), newItem.mod.getDescription())
                    && oldItem.mod.hasConfig() == newItem.mod.hasConfig()
                    && oldToggleStates.getOrDefault(oldKey, false)
                        .equals(nextToggleStates.getOrDefault(newKey, false))
                    && oldFavoriteStates.getOrDefault(oldKey, false)
                        .equals(nextFavoriteStates.getOrDefault(newKey, false));
            }
        }, false);

        items.clear();
        items.addAll(nextItems);
        toggleStates.clear();
        toggleStates.putAll(nextToggleStates);
        favoriteStates.clear();
        favoriteStates.putAll(nextFavoriteStates);
        diff.dispatchUpdatesTo(this);
    }

    public boolean isGroupHeader(int position) {
        return position >= 0 && position < items.size() && items.get(position).isGroup();
    }

    @NonNull
    @Override
    public RecyclerView.ViewHolder onCreateViewHolder(@NonNull ViewGroup parent, int viewType) {
        if (viewType == VIEW_TYPE_GROUP) {
            // Java Edition-style section header
            TextView title = new TextView(parent.getContext());
            float density = parent.getResources().getDisplayMetrics().density;
            // Tall enough for the 12dp header icon + text, otherwise the
            // drawable was cropped by the (previously 22dp) row height.
            RecyclerView.LayoutParams params = new RecyclerView.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, (int) (26 * density));
            params.setMargins((int) (8 * density), (int) (8 * density),
                (int) (8 * density), (int) (2 * density));
            title.setLayoutParams(params);
            title.setGravity(Gravity.CENTER_VERTICAL);
            title.setPadding((int) (4 * density), 0, (int) (4 * density), 0);
            title.setTextColor(GREEN_ACCENT);
            title.setTextSize(10);
            title.setLetterSpacing(0.15f);
            title.setTypeface(null, Typeface.BOLD);
            title.setSingleLine(true);
            title.setEllipsize(TextUtils.TruncateAt.END);
            title.setIncludeFontPadding(false);
            // Bound the icon explicitly so it fits the header row instead of
            // being clipped at its 24dp intrinsic size.
            Drawable headerIcon = androidx.core.content.ContextCompat.getDrawable(
                parent.getContext(), R.drawable.ic_modules);
            if (headerIcon != null) {
                int iconSize = (int) (12 * density);
                headerIcon.setBounds(0, 0, iconSize, iconSize);
            }
            title.setCompoundDrawables(headerIcon, null, null, null);
            title.setCompoundDrawablePadding((int)(6*density));
            title.setCompoundDrawableTintList(ColorStateList.valueOf(GREEN_ACCENT));
            title.setBackgroundResource(0);
            return new GroupViewHolder(title);
        }

        View v = LayoutInflater.from(parent.getContext())
            .inflate(R.layout.item_mod_menu_compact, parent, false);
        return new ModViewHolder(v);
    }

    @Override
    public void onBindViewHolder(@NonNull RecyclerView.ViewHolder holder, int position) {
        MenuItem item = items.get(position);
        if (item.isGroup()) {
            GroupViewHolder gh = (GroupViewHolder) holder;
            gh.title.setText(item.groupName != null ? item.groupName.toUpperCase() : "MODULES");
            return;
        }

        ModViewHolder modHolder = (ModViewHolder) holder;
        UnifiedMod mod = item.mod;

        modHolder.name.setText(mod.getName());
        
        // Description - shows description
        if (modHolder.desc != null) {
            String desc = mod.getDescription();
            if (desc != null && !desc.trim().isEmpty()) {
                modHolder.desc.setText(desc);
                modHolder.desc.setVisibility(View.VISIBLE);
            } else {
                modHolder.desc.setText(getDefaultDesc(mod));
                modHolder.desc.setVisibility(View.VISIBLE);
            }
        }

        if (modHolder.groupText != null) {
            // The group is already announced by the section header directly
            // above the row, so keep the in-row label hidden.
            modHolder.groupText.setVisibility(View.GONE);
            modHolder.groupText.setText(null);
        }

        // Icon handling.
        //
        // Both the inbuilt and external module icons are multi-colour art, so
        // they must be drawn untinted (a WHITE tint flattened the external
        // "modules" glyph into a solid white block, and the leftover tint from
        // a recycled row wiped the inbuilt icons out as well).
        modHolder.icon.setImageTintList(null);
        modHolder.icon.clearColorFilter();
        if (mod.getSource() == UnifiedMod.Source.INBUILT) {
            modHolder.icon.setImageResource(ModIconHelper.getModIcon(mod.getId()));
        } else {
            modHolder.icon.setImageResource(R.drawable.ic_modules);
        }

        boolean isEnabled = toggleStates.getOrDefault(mod.getStableKey(), false);
        boolean isFavorite = favoriteStates.getOrDefault(mod.getStableKey(), false);

        // Detach the listener left over from the previous bind BEFORE any
        // programmatic setChecked() below. This row may now represent a
        // different module (RecyclerView recycles rows as you scroll), and
        // a stale listener would toggle the *previous* module while it is
        // off-screen - which is why modules showed up "lit up" (enabled)
        // after scrolling even though they were never touched.
        if (modHolder.toggleSwitch != null) {
            modHolder.toggleSwitch.setOnCheckedChangeListener(null);
        }

        updateSwitchState(modHolder, isEnabled);
        updateFavoriteView(modHolder, isFavorite);
        updateCardState(modHolder, isEnabled);

        // Toggle via switch. The listener is (re)attached only after the
        // programmatic setChecked() calls, so it can fire on real user
        // input for the module this row currently represents - and only once.
        final android.widget.CompoundButton.OnCheckedChangeListener switchListener =
            (buttonView, isChecked) -> {
                toggleStates.put(mod.getStableKey(), isChecked);
                updateCardState(modHolder, isChecked);
                if (listener != null) {
                    listener.onToggle(mod, isChecked);
                }
            };
        if (modHolder.toggleSwitch != null) {
            modHolder.toggleSwitch.setOnCheckedChangeListener(switchListener);
        }

        // Also allow clicking whole card to toggle. Drive the switch
        // programmatically with the listener detached so the toggle fires
        // exactly once (previously the listener plus this click handler both
        // called onToggle, activating the module and showing its toast twice).
        View.OnClickListener toggleClick = v -> {
            boolean newState = !toggleStates.getOrDefault(mod.getStableKey(), false);
            toggleStates.put(mod.getStableKey(), newState);
            if (modHolder.toggleSwitch != null) {
                modHolder.toggleSwitch.setOnCheckedChangeListener(null);
                modHolder.toggleSwitch.setChecked(newState);
                modHolder.toggleSwitch.setOnCheckedChangeListener(switchListener);
            }
            updateCardState(modHolder, newState);
            if (listener != null) {
                listener.onToggle(mod, newState);
            }
        };

        if (modHolder.root != null) {
            modHolder.root.setOnClickListener(toggleClick);
        } else {
            modHolder.itemView.setOnClickListener(toggleClick);
        }

        if (modHolder.icon != null) {
            modHolder.icon.setOnClickListener(toggleClick);
        }

        modHolder.favoriteBtn.setOnClickListener(v -> {
            boolean favorite = !favoriteStates.getOrDefault(mod.getStableKey(), false);
            favoriteStates.put(mod.getStableKey(), favorite);
            updateFavoriteView(modHolder, favorite);
            if (listener != null) {
                listener.onFavoriteChanged(mod, favorite);
            }
        });

        if (mod.hasConfig()) {
            modHolder.configBtn.setVisibility(View.VISIBLE);
            modHolder.configBtn.setOnClickListener(v -> {
                if (listener != null) {
                    listener.onConfig(mod);
                }
            });
        } else {
            modHolder.configBtn.setVisibility(View.GONE);
        }
    }

    private String getDefaultDesc(UnifiedMod mod) {
        // Provide meaningful default descriptions for inbuilt mods
        String id = mod.getId();
        if (id == null) return "V Client module";
        switch (id) {
            case "quick_drop": return "Drop items quickly";
            case "camera": return "Toggle camera perspective";
            case "hud": return "Hide HUD elements";
            case "zoom": return "Zoom in view";
            case "fps_display": return "Show FPS counter";
            case "cps_display": return "Show CPS counter";
            case "hotbar_slot": return "Hotbar slot selector";
            default: return mod.getSource() == UnifiedMod.Source.INBUILT ? "Inbuilt module" : "External module";
        }
    }

    @Override
    public int getItemViewType(int position) {
        return items.get(position).isGroup() ? VIEW_TYPE_GROUP : VIEW_TYPE_MOD;
    }

    private void updateFavoriteView(ModViewHolder holder, boolean favorite) {
        int color = favorite ? 0xFFFFE070 : TEXT_DIM;
        holder.favoriteBtn.setImageTintList(ColorStateList.valueOf(color));
        holder.favoriteBtn.setAlpha(favorite ? 1f : 0.85f);
        holder.favoriteBtn.setContentDescription(holder.favoriteBtn.getContext().getString(
            favorite ? R.string.mod_menu_unfavorite : R.string.mod_menu_favorite));
    }

    private void updateSwitchState(ModViewHolder holder, boolean enabled) {
        if (holder.toggleSwitch != null) {
            holder.toggleSwitch.setChecked(enabled);
            // Java Edition-style green switch
            int[][] states = {{android.R.attr.state_checked}, {}};
            int thumbColorChecked = GREEN_ACCENT;
            int thumbColorUnchecked = TEXT_GREY;
            int trackColorChecked = Color.argb(100, Color.red(GREEN_ACCENT), Color.green(GREEN_ACCENT), Color.blue(GREEN_ACCENT));
            int trackColorUnchecked = 0xFF222222;
            holder.toggleSwitch.setThumbTintList(new ColorStateList(states, new int[]{thumbColorChecked, thumbColorUnchecked}));
            holder.toggleSwitch.setTrackTintList(new ColorStateList(states, new int[]{trackColorChecked, trackColorUnchecked}));
        }
        if (holder.statusText != null) {
            if (holder.statusText.getVisibility() == View.VISIBLE) {
                holder.statusText.setText(enabled ? R.string.mod_status_enabled : R.string.mod_status_disabled);
                holder.statusText.setTextColor(enabled ? GREEN_ACCENT : TEXT_DIM);
            }
        }
    }

    private void updateCardState(ModViewHolder holder, boolean enabled) {
        holder.itemView.setAlpha(1f);
        if (holder.icon != null) {
            holder.icon.setAlpha(enabled ? 1f : 0.55f);
        }
        if (holder.name != null) {
            holder.name.setTextColor(enabled ? TEXT_WHITE : TEXT_GREY);
        }
        if (holder.desc != null) {
            holder.desc.setTextColor(enabled ? TEXT_GREY : TEXT_DIM);
        }

        // Card background changes when enabled - Java Edition slot style
        if (holder.root != null) {
            holder.root.setBackgroundResource(enabled ? R.drawable.bg_jme_slot_enabled : R.drawable.bg_jme_slot);
        }

        // Icon background tint
        if (holder.iconBg != null) {
            holder.iconBg.setBackgroundResource(enabled ? R.drawable.bg_jme_slot_enabled : R.drawable.bg_jme_slot);
        }
        if (holder.icon != null) {
            // Never tint the module artwork itself - enabled rows simply draw
            // the icon at full strength, disabled rows dim it.
            holder.icon.setImageTintList(null);
            holder.icon.clearColorFilter();
        }
    }

    @Override
    public long getItemId(int position) {
        String key = items.get(position).stableKey();
        long hash = 0xcbf29ce484222325L;
        for (int i = 0; i < key.length(); i++) {
            hash ^= key.charAt(i);
            hash *= 0x100000001b3L;
        }
        return hash;
    }

    @Override
    public int getItemCount() {
        return items.size();
    }

    private static class MenuItem {
        final String groupId;
        final String groupName;
        final UnifiedMod mod;

        private MenuItem(String groupId, String groupName, UnifiedMod mod) {
            this.groupId = groupId;
            this.groupName = groupName;
            this.mod = mod;
        }

        static MenuItem group(String groupId, String groupName) {
            return new MenuItem(groupId, groupName, null);
        }

        static MenuItem mod(UnifiedMod mod) {
            return new MenuItem(null, null, mod);
        }

        boolean isGroup() {
            return mod == null;
        }

        String stableKey() {
            return isGroup() ? "group:" + groupId : "mod:" + mod.getStableKey();
        }
    }

    static class GroupViewHolder extends RecyclerView.ViewHolder {
        TextView title;

        GroupViewHolder(View itemView) {
            super(itemView);
            title = (TextView) itemView;
        }
    }

    static class ModViewHolder extends RecyclerView.ViewHolder {
        View root;
        View iconBg;
        ImageView icon;
        TextView name;
        TextView desc;
        TextView statusText;
        TextView groupText;
        ImageButton favoriteBtn;
        ImageButton configBtn;
        SwitchMaterial toggleSwitch;

        ModViewHolder(View itemView) {
            super(itemView);
            root = itemView.findViewById(R.id.mod_card_root);
            if (root == null) root = itemView;
            iconBg = itemView.findViewById(R.id.mod_card_icon_bg);
            icon = itemView.findViewById(R.id.mod_card_icon);
            name = itemView.findViewById(R.id.mod_card_name);
            desc = itemView.findViewById(R.id.mod_card_desc);
            statusText = itemView.findViewById(R.id.mod_card_status);
            groupText = itemView.findViewById(R.id.mod_card_group);
            favoriteBtn = itemView.findViewById(R.id.mod_card_favorite);
            configBtn = itemView.findViewById(R.id.mod_card_config);
            toggleSwitch = itemView.findViewById(R.id.mod_card_switch);
        }
    }
}
